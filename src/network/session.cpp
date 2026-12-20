#include "network/session.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/world_checkpoint.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
#include "utils/defer.hpp"
#include "utils/platform_specific.hpp"
#include <deque>
#include <fstream>

namespace net {
namespace {
struct local_pipe {
    std::deque<packet> inbox[2];
    size_t             bytes[2]{};
    bool               closed[2]{};
};
struct channel {
    std::unique_ptr<tcp_channel> tcp;
    std::shared_ptr<local_pipe>  local;
    int                          side{};
    ~channel() {
        if (local)
            local->closed[side] = true;
    }
    auto closed() const -> bool { return tcp ? tcp->closed() : local->closed[1 - side]; }
    auto connected() const -> bool { return tcp ? tcp->connected() : !closed(); }
    auto pending_bytes() const -> size_t { return tcp ? tcp->pending_bytes() : local->bytes[1 - side]; }
    void queue(const message& value) {
        auto bytes = encode(value);
        if (tcp)
            tcp->queue(std::move(bytes));
        else {
            auto& total = local->bytes[1 - side];
            if (closed() || total + bytes.size() > 16u * 1024u * 1024u)
                throw std::runtime_error("local session backlog/closed");
            total += bytes.size();
            local->inbox[1 - side].push_back(std::move(bytes));
        }
    }
    auto pump() -> std::vector<packet> {
        if (tcp)
            return tcp->pump();
        std::vector<packet> result;
        auto&               inbox = local->inbox[side];
        while (!inbox.empty()) {
            result.push_back(std::move(inbox.front()));
            inbox.pop_front();
        }
        local->bytes[side] = 0;
        return result;
    }
};
constexpr size_t max_requests = 8;
}
struct server_session::impl {
    game_state                    game;
    std::unique_ptr<tcp_listener> listener;
    struct peer {
        std::unique_ptr<channel>                connection;
        player_id                               player{};
        uint64_t                                connection_id{};
        bool                                    rejected{};
        size_t                                  region_cursor{};
        uint64_t                                deposit_revision{};
        std::optional<uint64_t>                 vessel_tick;
        std::unordered_map<vessel_id, uint32_t> layout_revisions;
        std::map<container_ref, uint32_t>       inventory_revisions;
        void                                    send_deposits(const game_state& game) {
            auto changed = game.deposits_since(deposit_revision);
            if (changed.empty())
                return;
            deposit_revision = changed.back().revision;
            connection->queue(deposit_states{std::move(changed)});
        }
        void send_vessels(const vessel_snapshot& snapshot) {
            std::map<container_ref, uint32_t> current;
            const auto                        send_inventory = [&](container_ref ref, uint32_t revision, const auto& inventories) {
                current[ref] = revision;
                if (const auto known = inventory_revisions.find(ref); known == inventory_revisions.end() || known->second != revision)
                    connection->queue(container_contents{ref, revision, *inventories});
            };
            for (const auto& w : snapshot.character_walkers)
                send_inventory({container_kind::character_walker, w.id}, w.inventory_revision, w.inventories);
            for (const auto& c : snapshot.cargo_crates)
                send_inventory({container_kind::cargo_crate, c.id}, c.inventory_revision, c.inventories);
            inventory_revisions = std::move(current);
            std::erase_if(layout_revisions, [&](const auto& item) { return std::ranges::find(snapshot.vessels, item.first, &vessel_state::id) == snapshot.vessels.end(); });
            for (const auto& v : snapshot.vessels) {
                if (layout_revisions[v.id] == v.layout_revision)
                    continue;
                connection->queue(vessel_layout{v.id, *v.group});
                layout_revisions[v.id] = v.layout_revision;
            }
            connection->queue(snapshot);
            vessel_tick = snapshot.tick;
        }

        terrain_system::chunk_id_set          pending;
        terrain_system::chunk_id_set          running;
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    };
    std::vector<std::unique_ptr<peer>> peers;
    uint64_t                           next_connection_id{1};
    struct completion {
        uint64_t                            connection_id;
        terrain_system::authoritative_chunk snapshot;
    };
    std::mutex              completed_mutex;
    std::vector<completion> completed;
    task_group              jobs;
    // The volumes file the last save wrote or the loaded world named, so unchanged volumes are not
    // written again and files no checkpoint names can be removed.
    std::filesystem::path   volumes_directory;
    uint64_t                volumes_revision{}, volumes_file{};
    impl(uint64_t seed, player_game_control_mode_allowed allowed_control_modes, carry_model carry)
        : game(seed, false, allowed_control_modes, carry) { game.attach_client_jobs(jobs); }
    ~impl() {
        perf_zone_cpu zone("server:shutdown");
        jobs.cancel_and_wait();
        game.close();
    }
};
server_session::server_session(uint64_t seed, player_game_control_mode_allowed allowed_control_modes, carry_model carry)
    : m_impl(std::make_unique<impl>(seed, allowed_control_modes, carry)) {}
server_session::~server_session() = default;
auto server_session::listen(uint16_t port) -> void { m_impl->listener = std::make_unique<tcp_listener>(port); }
auto server_session::port() const -> uint16_t { return m_impl->listener ? m_impl->listener->port() : 0; }
auto server_session::state() const -> const game_state& { return m_impl->game; }
auto server_session::tick(thread_pool& workers) -> void { gameplay_tick(m_impl->game, &workers); }
auto server_session::save_world(const std::filesystem::path& directory) const -> void {
    perf_zone_cpu zone("server:save_world");
    std::filesystem::create_directories(directory);
    const auto                   path = directory / "world.bin";
    static std::atomic<uint64_t> sequence{};
    const auto                   suffix   = fmt::format(".{}.{}.tmp", process_run_id(), sequence++);
    const auto                   staged   = directory / ("world.bin" + suffix);
    const auto                   previous = directory / ("world.bin.bak" + suffix);
    defer                        cleanup([&] {
        std::error_code ignored;
        std::filesystem::remove(staged, ignored);
        std::filesystem::remove(previous, ignored);
    });
    const auto&                  terrain          = state().terrain_world();
    auto&                        self             = *m_impl;
    const bool                   same_directory   = self.volumes_directory == directory;
    const auto                   revision         = terrain.volumes_revision();
    const auto                   previous_volumes = same_directory ? self.volumes_file : 0;
    uint64_t                     volumes          = previous_volumes;
    if (!same_directory || revision != self.volumes_revision || (volumes && !std::filesystem::exists(directory / terrain_volumes_file_name(volumes)))) {
        const auto snapshot = terrain.volumes_snapshot();
        volumes             = snapshot.chunks.empty() && snapshot.boxes.empty() ? 0 : write_terrain_volumes(directory, snapshot);
    }
    write_world_checkpoint(staged, {
                                       .options         = {terrain.seed(), state().carry, state().allowed_control_modes, name},
                                       .edits           = terrain.edits_snapshot(),
                                       .next_edit_id    = terrain.next_edit_id(),
                                       .terrain_volumes = volumes,
                                       .simulation      = state().save_vessels(),
    });
    if (std::filesystem::exists(path)) {
        std::filesystem::copy_file(path, previous);
        replace_file(previous, directory / "world.bin.bak");
    }
    replace_file(staged, path);
    // world.bin names the new volumes and world.bin.bak the previous ones; others are unused.
    if (same_directory)
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            const auto file = entry.path().filename().string();
            if (file.starts_with("terrain-") && file != terrain_volumes_file_name(volumes) && file != terrain_volumes_file_name(previous_volumes)) {
                std::error_code ignored;
                std::filesystem::remove(entry.path(), ignored);
            }
        }
    self.volumes_directory = directory;
    self.volumes_revision  = revision;
    self.volumes_file      = volumes;
}
auto server_session::create_world(const std::filesystem::path& directory, const world_options& options) -> std::unique_ptr<server_session> {
    if (!directory.parent_path().empty())
        std::filesystem::create_directories(directory.parent_path());
    if (!std::filesystem::create_directory(directory))
        throw std::runtime_error("save slot already exists: " + directory.string());
    auto game  = std::make_unique<server_session>(options.seed, options.allowed_control_modes, options.carry);
    game->name = options.name;
    game->save_world(directory);
    return game;
}
auto server_session::inspect_world(const std::filesystem::path& directory) -> world_summary {
    world_summary out;
    try {
        auto path = directory / "world.bin";
        if (!std::filesystem::exists(path))
            path = directory / "world.bin.bak";
        const auto checkpoint = read_world_checkpoint(path);
        out.options           = checkpoint.options;
        out.tick              = checkpoint.simulation.tick;
        out.vessels           = checkpoint.simulation.vessels.size();
        out.character_walkers = checkpoint.simulation.character_walkers.size();
        out.cargo_crates      = checkpoint.simulation.cargo_crates.size();
    } catch (const checkpoint_build_mismatch&) {
        out.problem = "Saved by a different game build.";
    } catch (const std::exception& error) {
        out.problem = error.what();
    }
    return out;
}
auto server_session::load_world(const std::filesystem::path& directory, std::optional<uint64_t> new_world_seed, bool wipe_incompatible_build, const std::optional<world_options>& changes) -> std::unique_ptr<server_session> {
    perf_zone_cpu zone("server:load_world");
    const auto    primary = directory / "world.bin";
    const auto    backup  = directory / "world.bin.bak";
    auto          path    = primary;
    if (!std::filesystem::exists(path)) {
        if (std::filesystem::exists(backup))
            path = backup;
        else if (new_world_seed)
            return std::make_unique<server_session>(*new_world_seed);
        else
            throw std::runtime_error("no saved game in " + directory.string());
    }
    world_checkpoint checkpoint;
    try {
        checkpoint = read_world_checkpoint(path);
    } catch (const checkpoint_build_mismatch& error) {
        if (!wipe_incompatible_build || !new_world_seed)
            throw;
        for (const auto& file : {primary, backup}) {
            const auto status = std::filesystem::symlink_status(file);
            if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))
                throw std::runtime_error("save checkpoint is not a regular file: " + file.string());
        }
        auto result = std::make_unique<server_session>(*new_world_seed);
        log_warn("Wiping incompatible saved game in {}: {}", directory.string(), error.what());
        std::filesystem::remove(backup);
        std::filesystem::remove(primary);
        for (const auto& entry : std::filesystem::directory_iterator(directory))
            if (entry.path().filename().string().starts_with("terrain-"))
                std::filesystem::remove(entry.path());
        return result;
    }
    const auto& options = changes.value_or(checkpoint.options);
    auto        result  = std::make_unique<server_session>(checkpoint.options.seed, options.allowed_control_modes, checkpoint.options.carry);
    result->name        = options.name;
    auto& game          = result->m_impl->game;
    game.restore_world(checkpoint.simulation, checkpoint.edits, checkpoint.terrain_volumes ? read_terrain_volumes(directory, checkpoint.terrain_volumes) : terrain_system::terrain_volumes{}, checkpoint.next_edit_id);
    result->m_impl->volumes_directory = directory;
    result->m_impl->volumes_revision  = game.terrain_world().volumes_revision();
    result->m_impl->volumes_file      = checkpoint.terrain_volumes;
    return result;
}
auto server_session::pump(thread_pool& workers) -> void {
    perf_zone_cpu zone("server:network");
    auto&         self = *m_impl;
    self.jobs.rethrow_if_failed();
    if (self.listener)
        for (size_t i = 0; i < 16; ++i) {
            auto socket = self.listener->accept();
            if (!socket)
                break;
            if (self.peers.size() >= 16)
                continue;
            auto peer             = std::make_unique<impl::peer>();
            peer->connection      = std::make_unique<channel>();
            peer->connection->tcp = std::move(socket);
            self.peers.push_back(std::move(peer));
        }
    std::vector<impl::completion> completed;
    {
        std::scoped_lock lock(self.completed_mutex);
        completed.swap(self.completed);
    }
    for (auto& item : self.peers) {
        auto& peer = *item;
        try {
            for (const auto& bytes : peer.connection->pump()) {
                auto value = decode(bytes);
                if (!peer.player && !peer.rejected) {
                    const auto* greeting = std::get_if<hello>(&value);
                    if (!greeting)
                        throw std::runtime_error("expected build handshake");
                    if (!same_build(greeting->build)) {
                        peer.connection->queue(rejected{"Server requires the same build ID (" + std::string{build_identity::id} + ")"});
                        peer.rejected = true;
                        continue;
                    }
                    if (peer.connection->tcp && greeting->credential == local_owner_key)
                        throw std::invalid_argument("local player profile unavailable remotely");
                    if (!self.next_connection_id)
                        throw std::overflow_error("connection identities exhausted");
                    peer.connection_id = self.next_connection_id++;
                    peer.player        = self.game.register_player(greeting->build, greeting->credential);
                    peer.connection->queue(welcome{peer.player, self.game.terrain_world().seed(), self.game.allowed_control_modes, self.game.carry});
                    const auto vessels = self.game.vessels();
                    peer.send_deposits(self.game);
                    peer.send_vessels(vessels);
                    // Regions precede ready. The client cannot generate edited terrain during join.
                    for (const auto& region : self.game.regions_since(0)) {
                        peer.connection->queue(region);
                        ++peer.region_cursor;
                    }
                    peer.connection->queue(ready{});
                } else if (!peer.rejected) {
                    if (const auto* command = std::get_if<command_request>(&value))
                        peer.connection->queue(receipt{command->sequence, self.game.submit_command(peer.player, *command)});
                    else if (const auto* request = std::get_if<chunk_request>(&value)) {
                        if (peer.pending.size() + peer.running.size() >= max_requests && !peer.running.contains(request->id) && !peer.pending.contains(request->id))
                            throw std::runtime_error("too many terrain requests");
                        if (!peer.running.contains(request->id))
                            peer.pending.insert(request->id);
                    } else
                        throw std::runtime_error("unexpected client message");
                }
            }
            if (peer.connection->closed())
                throw std::runtime_error("connection closed");
            if (!peer.player && std::chrono::steady_clock::now() > peer.deadline)
                throw std::runtime_error("handshake timed out");
            if (!peer.player || peer.rejected)
                continue;
            for (const auto& region : self.game.regions_since(peer.region_cursor)) {
                peer.connection->queue(region);
                ++peer.region_cursor;
            }
            for (const auto& result : self.game.take_command_results(peer.player))
                peer.connection->queue(result);
            // Send fresh motion before bulk terrain, and avoid building a queue of stale poses.
            const auto vessels = self.game.vessels();
            if ((!peer.vessel_tick || vessels.tick >= *peer.vessel_tick + 3) && peer.connection->pending_bytes() < 256u * 1024u) {
                peer.send_deposits(self.game);
                peer.send_vessels(vessels);
            }
            for (const auto& done : completed)
                if (done.connection_id == peer.connection_id) {
                    peer.running.erase(done.snapshot.id);
                    if (done.snapshot.revision == self.game.terrain_world().edit_revision())
                        peer.connection->queue(done.snapshot);
                    else
                        peer.pending.insert(done.snapshot.id);
                }
            while (!peer.pending.empty() && peer.running.size() < 2) {
                const auto id = *peer.pending.begin();
                peer.pending.erase(id);
                peer.running.insert(id);
                const auto revision      = self.game.terrain_world().edit_revision();
                const auto connection_id = peer.connection_id;
                if (!self.jobs.submit(workers, [&self, id, revision, connection_id] {
                    perf_zone_cpu zone("server:terrain_snapshot");
                    auto chunk=self.game.calculate_chunk(id);
                    std::scoped_lock lock(self.completed_mutex);
                    self.completed.push_back({connection_id,{id,revision,std::move(chunk)}}); }, std::min<int32_t>(14, workers.max_priority()), "terrain:authoritative_snapshot"))
                    throw std::runtime_error("server jobs closed");
            }
        } catch (const std::exception& error) {
            log_info("peer {} disconnected: {}", peer.player, error.what());
            if (peer.player)
                self.game.disconnect_player(peer.player);
            peer.connection.reset();
        }
    }
    std::erase_if(self.peers, [](const auto& peer) { return !peer->connection; });
}
struct client_session::impl {
    std::unique_ptr<channel>                                                    connection;
    std::unique_ptr<server_session>                                             local_server;
    std::unique_ptr<game_state>                                                 replica;
    player_id                                                                   player{};
    bool                                                                        ready{};
    uint64_t                                                                    sequence{1};
    bool                                                                        awaiting_receipt{};
    std::deque<game_command>                                                    commands;
    std::unordered_map<vessel_id, std::shared_ptr<const structure_rigid_group>> layouts;
    struct received_inventories {
        uint32_t                                               revision{};
        std::shared_ptr<const std::vector<inventory_instance>> inventories;
    };
    std::map<container_ref, received_inventories> inventories;
    std::optional<game_command>                   control;
    std::chrono::steady_clock::time_point         next_control{};
    std::vector<client_receipt>                   receipts;
    std::vector<command_result>                   results;
    terrain_system::chunk_id_set                  outstanding;
    terrain_system::chunk_id_set                  explicit_requests;
    uint64_t                                      seen_data{UINT64_MAX}, seen_edits{UINT64_MAX}, seen_requests{UINT64_MAX};
    std::deque<terrain_system::chunk_id>          wanted;
    bool                                          handshake_started{};
    std::chrono::steady_clock::time_point         deadline{};
};
client_session::client_session(std::unique_ptr<impl> value)
    : m_impl(std::move(value)) {}
client_session::~client_session() = default;
auto client_session::local(uint64_t seed, player_game_control_mode_allowed allowed_control_modes) -> std::unique_ptr<client_session> {
    return local(std::make_unique<server_session>(seed, allowed_control_modes));
}
auto client_session::local(std::unique_ptr<server_session> authority) -> std::unique_ptr<client_session> {
    auto value               = std::make_unique<impl>();
    value->local_server      = std::move(authority);
    auto pipe                = std::make_shared<local_pipe>();
    value->connection        = std::make_unique<channel>();
    value->connection->local = pipe;
    value->connection->side  = 0;
    auto peer                = std::make_unique<server_session::impl::peer>();
    peer->connection         = std::make_unique<channel>();
    peer->connection->local  = pipe;
    peer->connection->side   = 1;
    value->local_server->m_impl->peers.push_back(std::move(peer));
    value->connection->queue(hello{.build = std::string{build_identity::id}, .credential = local_owner_key});
    return std::unique_ptr<client_session>(new client_session(std::move(value)));
}
auto client_session::connect(std::string_view endpoint, owner_key credential) -> std::unique_ptr<client_session> {
    log_info("connecting to {} (initial connection retries for up to 30 seconds)", endpoint);
    auto value             = std::make_unique<impl>();
    value->connection      = std::make_unique<channel>();
    value->connection->tcp = tcp_channel::connect(endpoint);
    value->connection->queue(hello{.build = std::string{build_identity::id}, .credential = credential});
    return std::unique_ptr<client_session>(new client_session(std::move(value)));
}
auto client_session::ready() const noexcept -> bool { return m_impl->ready; }
auto client_session::player() const -> player_id { return m_impl->player; }
auto client_session::state() -> game_state& {
    if (!ready())
        throw std::logic_error("client handshake incomplete");
    return *m_impl->replica;
}
auto client_session::save_local(const std::filesystem::path& directory) const -> void {
    if (!m_impl->local_server)
        throw std::logic_error("only the authority may save a game");
    m_impl->local_server->save_world(directory);
}
auto client_session::tick_local(thread_pool& workers) -> void {
    if (m_impl->local_server)
        m_impl->local_server->tick(workers);
}
auto client_session::submit(game_command command) -> void {
    if (!ready())
        throw std::logic_error("client handshake incomplete");
    if (m_impl->commands.size() >= 64)
        throw std::runtime_error("client command queue full");
    m_impl->commands.push_back(std::move(command));
}
auto client_session::set_control(game_command command) -> void {
    if (!ready())
        throw std::logic_error("client handshake incomplete");
    m_impl->control = std::move(command);
}

auto client_session::take_receipts() -> std::vector<client_receipt> { return std::exchange(m_impl->receipts, {}); }
auto client_session::take_results() -> std::vector<command_result> { return std::exchange(m_impl->results, {}); }
auto client_session::request_chunk(terrain_system::chunk_id id) -> void {
    if (!valid_chunk_id(id))
        throw std::invalid_argument("invalid chunk address");
    if (m_impl->explicit_requests.size() >= 64)
        throw std::runtime_error("client request queue full");
    m_impl->explicit_requests.insert(id);
}
auto client_session::pump(thread_pool& workers) -> void {
    perf_zone_cpu zone("client:network");
    auto&         self = *m_impl;
    if (self.local_server)
        self.local_server->pump(workers);
    const auto incoming = self.connection->pump();
    if (!self.handshake_started && self.connection->connected()) {
        self.handshake_started = true;
        self.deadline          = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    }
    for (const auto& bytes : incoming) {
        auto value = decode(bytes);
        if (const auto* refusal = std::get_if<rejected>(&value))
            throw std::runtime_error(refusal->reason);
        if (const auto* greeting = std::get_if<welcome>(&value)) {
            if (self.replica)
                throw std::runtime_error("duplicate server welcome");
            self.player  = greeting->player;
            self.replica = std::make_unique<game_state>(greeting->seed, true, greeting->allowed_control_modes, greeting->carry);
        } else if (!self.replica)
            throw std::runtime_error("server sent data before welcome");
        else if (std::holds_alternative<net::ready>(value)) {
            if (self.ready)
                throw std::runtime_error("duplicate server ready");
            self.ready = true;
        } else if (const auto* region = std::get_if<terrain_system::authoritative_region>(&value))
            self.replica->apply_server_region(*region);
        else if (auto* layout = std::get_if<vessel_layout>(&value)) {
            if (!self.layouts.contains(layout->vessel) && self.layouts.size() >= 2 * k_max_vessels)
                throw std::runtime_error("excessive vessel layouts");
            self.layouts[layout->vessel] = std::make_shared<structure_rigid_group>(std::move(layout->group));
        } else if (auto* contents = std::get_if<container_contents>(&value)) {
            std::vector<item_id> ids;
            if (!valid_inventories(contents->container.kind, contents->inventories, UINT64_MAX, ids))
                throw std::runtime_error("invalid container contents");
            if (!self.inventories.contains(contents->container) && self.inventories.size() >= 2 * (k_max_character_walkers + k_max_cargo_crates))
                throw std::runtime_error("excessive container contents");
            self.inventories[contents->container] = {contents->revision, std::make_shared<const std::vector<inventory_instance>>(std::move(contents->inventories))};
        } else if (const auto* deposits = std::get_if<deposit_states>(&value)) {
            if (deposits->changed.size() > 65536)
                throw std::runtime_error("excessive deposit states");
            self.replica->apply_server_deposits(deposits->changed);
        } else if (auto* vessels = std::get_if<vessel_snapshot>(&value)) {
            const auto resolve = [&](container_ref ref, uint32_t revision) {
                const auto found = self.inventories.find(ref);
                if (found == self.inventories.end() || found->second.revision != revision)
                    throw std::runtime_error("missing container contents baseline");
                return found->second.inventories;
            };
            for (auto& w : vessels->character_walkers)
                w.inventories = resolve({container_kind::character_walker, w.id}, w.inventory_revision);
            for (auto& c : vessels->cargo_crates)
                c.inventories = resolve({container_kind::cargo_crate, c.id}, c.inventory_revision);
            std::erase_if(self.inventories, [&](const auto& item) {
                const auto& ref = item.first;
                return ref.kind == container_kind::character_walker ? std::ranges::find(vessels->character_walkers, ref.id, &character_walker_state::id) == vessels->character_walkers.end()
                                                                    : std::ranges::find(vessels->cargo_crates, ref.id, &cargo_crate_state::id) == vessels->cargo_crates.end();
            });
            for (auto& v : vessels->vessels) {
                auto it = self.layouts.find(v.id);
                if (it == self.layouts.end() || it->second->revision != v.layout_revision)
                    throw std::runtime_error("missing vessel layout baseline");
                v.group = it->second;
            }
            std::erase_if(self.layouts, [&](const auto& item) { return std::ranges::find(vessels->vessels, item.first, &vessel_state::id) == vessels->vessels.end(); });
            self.replica->apply_server_vessels(std::move(*vessels));
        } else if (const auto* snapshot = std::get_if<terrain_system::authoritative_chunk>(&value)) {
            if (!self.outstanding.erase(snapshot->id))
                throw std::runtime_error("unsolicited chunk snapshot");
            if (self.replica->apply_server_chunk(*snapshot))
                self.explicit_requests.erase(snapshot->id);
            self.seen_data = UINT64_MAX; // Retry a rejected snapshot even when no new data published.
        } else if (const auto* acknowledgement = std::get_if<receipt>(&value)) {
            if (!self.awaiting_receipt || acknowledgement->sequence != self.sequence)
                throw std::runtime_error("unexpected command receipt");
            if (acknowledgement->value.status == command_status::queued)
                ++self.sequence;
            self.awaiting_receipt = false;
            self.receipts.push_back({*acknowledgement, std::move(self.commands.front())});
            self.commands.pop_front();
        } else if (const auto* result = std::get_if<command_result>(&value)) {
            if (result->player != self.player)
                throw std::runtime_error("result player mismatch");
            self.results.push_back(*result);
        } else
            throw std::runtime_error("unexpected server message");
    }
    if (self.connection->closed())
        throw std::runtime_error("server disconnected");
    if (!self.ready) {
        if (self.handshake_started && std::chrono::steady_clock::now() > self.deadline)
            throw std::runtime_error("server handshake timed out");
        return;
    }
    if (!self.awaiting_receipt && self.commands.empty() && self.control && std::chrono::steady_clock::now() >= self.next_control) {
        self.commands.emplace_back(*self.control);
        self.control.reset();
        self.next_control = std::chrono::steady_clock::now() + std::chrono::milliseconds{50};
    }
    if (!self.awaiting_receipt && !self.commands.empty()) {
        self.connection->queue(command_request{self.sequence, self.commands.front()});
        self.awaiting_receipt = true;
    }
    const auto& world   = self.replica->terrain_world();
    auto        request = [&](terrain_system::chunk_id id) {
        if (self.outstanding.size() < max_requests && !self.outstanding.contains(id)) {
            self.connection->queue(chunk_request{id});
            self.outstanding.insert(id);
        }
    };
    std::erase_if(self.explicit_requests, [&](auto id) { return world.chunk_is_current(id); });
    for (auto id : self.explicit_requests)
        if (!world.chunk_is_current(id))
            request(id);
    // Request coarse cover first so edits to a large visible area can become drawable promptly.
    const auto data = world.data_revision(), edits = world.edit_revision(), requests = self.replica->terrain_loading.request_revision();
    if (data != self.seen_data || edits != self.seen_edits || requests != self.seen_requests) {
        auto wanted = world.missing_authoritative_chunks(self.replica->terrain_loading.requested_chunks());
        std::sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) { return a.first.lod != b.first.lod ? a.first.lod > b.first.lod : a.second < b.second; });
        self.wanted.clear();
        for (auto [id, distance] : wanted)
            self.wanted.push_back(id);
        self.seen_data     = data;
        self.seen_edits    = edits;
        self.seen_requests = requests;
    }
    while (!self.wanted.empty() && self.outstanding.size() < max_requests) {
        const auto id = self.wanted.front();
        self.wanted.pop_front();
        request(id);
    }
}
}
