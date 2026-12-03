#pragma once

#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include "physics/physics_world.hpp"
#include "runtime/build_compatibility.hpp"

// Server simulation, or a world replica with command execution and identity allocation disabled.
// Presentation reads the replica; only the connection may import authoritative region/chunk data.
struct game_state {
    explicit game_state(uint64_t seed = 0, bool replica = false, player_game_control_mode_allowed allowed = {})
        : allowed_control_modes(allowed)
        , m_terrain_world(seed, replica)
        , m_replica(replica) { terrain_loading.attach_jobs(m_session_jobs); }
    ~game_state() { close(); }
    const player_game_control_mode_allowed allowed_control_modes;
    auto                                   attach_client_jobs(task_group& jobs) -> void { jobs.attach_to(m_session_jobs); }

    auto               register_player(std::string_view build = build_identity::id, owner_key key = {}) -> player_id;
    auto               disconnect_player(player_id player) -> void;
    auto               submit_command(player_id authenticated_player, command_request request) -> command_receipt;
    auto               take_command_results(player_id player) -> std::vector<command_result>;
    [[nodiscard]] auto tick_number() const -> uint64_t;
    [[nodiscard]] auto terrain_world() const noexcept -> const terrain_system::world& { return m_terrain_world; }
    auto               close() noexcept -> void;

    [[nodiscard]] auto is_replica() const noexcept -> bool { return m_replica; }
    auto               apply_server_region(const terrain_system::authoritative_region& value) -> void { m_terrain_world.apply_authoritative_region(value); }
    auto               apply_server_chunk(const terrain_system::authoritative_chunk& value) -> bool { return m_terrain_world.apply_authoritative_chunk(value); }
    auto               regions_since(size_t index) const -> std::vector<terrain_system::authoritative_region>;
    auto               calculate_chunk(terrain_system::chunk_id id) -> terrain_system::chunk {
        if (m_replica)
            throw std::logic_error("replica cannot calculate edited terrain");
        return m_terrain_world.get_or_create_chunk(id);
    }

    auto request_physics() -> physics_world& {
        std::scoped_lock lock(m_command_mutex);
        if (m_replica)
            throw std::logic_error("a client replica cannot own simulation physics");
        if (m_closed)
            throw std::logic_error("a closed session cannot initialize physics");
        if (!m_physics) {
            m_physics = std::make_unique<physics_world>();
            m_physics->initialize();
        }
        return *m_physics;
    }
    [[nodiscard]] auto physics() const noexcept -> const physics_world* { return m_physics.get(); }
    [[nodiscard]] auto has_physics() const noexcept -> bool { return bool(m_physics); }
    auto               save_vessels() const -> vessel_checkpoint;
    auto               restore_world(const vessel_checkpoint& saved, std::span<const terrain_system::terrain_edit> edits) -> void;
    auto               vessels() const -> vessel_snapshot;
    auto               apply_server_vessels(vessel_snapshot value) -> bool;
    auto               sample_vessels(double server_time) const -> std::vector<vessel_state>;

private:
    friend auto gameplay_tick(game_state&, float) -> void;
    friend auto update_terrain_loading(game_state&, thread_pool&) -> void;
    auto        apply_tick_commands() -> bool;
    auto        apply_vessel_command(player_id player, const game_command& command, command_result& result) -> void;
    auto        publish_vessels() -> void;
    auto        step_vessels(float dt) -> void;
    struct simulated_vessel {
        player_id                                    owner{};
        handle_rigid_body                            body;
        std::shared_ptr<const structure_rigid_group> group;
        float                                        throttle{};
        double                                       control_until{};
    };
    auto                                              placement_blocked(vessel_id ignore, const structure_part& part, glm::dvec3 origin, glm::quat rotation) const -> bool;
    std::unordered_map<vessel_id, simulated_vessel>   m_vessels;
    vessel_id                                         m_next_vessel{1};
    double                                            m_simulation_time{};
    vessel_snapshot                                   m_vessel_snapshot;
    std::deque<vessel_snapshot>                       m_vessel_history;
    terrain_system::world                             m_terrain_world;
    task_group                                        m_session_jobs;
    std::unique_ptr<physics_world>                    m_physics;
    bool                                              m_replica{};
    std::vector<terrain_system::authoritative_region> m_regions;
    struct pending_command {
        server_command_id id;
        player_id         player;
        command_request   request;
    };
    mutable std::mutex                       m_command_mutex;
    std::unordered_map<player_id, uint64_t>  m_players;
    std::vector<pending_command>             m_pending_commands;
    std::vector<command_result>              m_results;
    std::unordered_map<player_id, owner_key> m_owner_keys;
    player_id                                m_next_player{1};
    server_command_id                        m_next_command{1};
    uint64_t                                 m_tick{};
    bool                                     m_closed{};

public:
    // Loading requests are transient scheduling data, independent of authoritative world edits.
    // Declared after the world so its task group also closes before world destruction.
    terrain_system::world_partition terrain_loading;
};

auto gameplay_tick(game_state& state, float fixed_dt) -> void;
auto update_terrain_loading(game_state& state, thread_pool& workers) -> void;
