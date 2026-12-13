#include "runtime/headless.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "log/log.hpp"
#include "network/owner_profile.hpp"
#include "network/session.hpp"
#include "runtime/build_compatibility.hpp"
#include "serial/binary.hpp"
#include "utils/defer.hpp"
#include <charconv>
#include <csignal>
#include <fmt/format.h>
#include <fmt/std.h>

namespace {
volatile std::sig_atomic_t stop_requested{};
void                       request_stop(int) { stop_requested = 1; }
auto                       run_network_loop(const launch_options& options, const path_config& paths, bool host) -> int {
    stop_requested                                    = 0;
    const auto                           previous_int = std::signal(SIGINT, request_stop), previous_term = std::signal(SIGTERM, request_stop);
    defer                                restore_signals([&] {
        std::signal(SIGINT, previous_int);
        std::signal(SIGTERM, previous_term);
    });
    thread_pool                          workers;
    std::unique_ptr<net::server_session> server;
    std::unique_ptr<net::client_session> client;
    if (host) {
        const auto& save_path = *options.headless_server_save_path;
        try {
            server = net::server_session::load_world(save_path, 0xC0FFEE1234ULL, options.dev_wipe_incompatible_version_save);
        } catch (const std::exception& error) {
            log_error("Server refused to start with save directory {}: {}", save_path, error.what());
            throw;
        }
        unsigned    port{};
        const auto& text = *options.headless_server_port;
        std::from_chars(text.data(), text.data() + text.size(), port);
        server->listen(static_cast<uint16_t>(port));
        server->save_world(save_path);
        fmt::print("Server listening on IPv4 TCP port {}, build {}. Ctrl+C stops and saves the world.\n", server->port(), build_identity::id);
        std::fflush(stdout);
    } else
        client = net::client_session::connect(*options.multiplayer_join_target, net::profile_for_server(paths.config.front(), *options.multiplayer_join_target));
    auto     previous = std::chrono::steady_clock::now(), last_save = previous;
    double   accumulated    = 0;
    uint64_t saved_revision = server ? server->state().terrain_world().edit_revision() : 0;
    bool     had_vessels    = server && !server->state().vessels().vessels.empty();
    bool     announced      = false;
    while (!stop_requested) {
        const auto now  = std::chrono::steady_clock::now();
        accumulated    += std::min(std::chrono::duration<double>(now - previous).count(), 0.25);
        previous        = now;
        if (server) {
            server->pump(workers);
            while (accumulated >= 1.0 / 60) {
                server->tick();
                accumulated -= 1.0 / 60;
            }
            const auto revision = server->state().terrain_world().edit_revision();
            if (now - last_save >= std::chrono::seconds{1}) {
                const bool has_vessels = !server->state().vessels().vessels.empty();
                if (revision != saved_revision || has_vessels || had_vessels)
                    server->save_world(*options.headless_server_save_path);
                had_vessels    = has_vessels;
                saved_revision = revision;
                last_save      = now;
            }
        } else {
            client->pump(workers);
            if (client->ready() && !announced) {
                fmt::print("Connected as server player {} (headless observer). Ctrl+C stops.\n", client->player());
                std::fflush(stdout);
                announced = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    if (server)
        server->save_world(*options.headless_server_save_path);
    return 0;
}
}

auto run_shared_launch(launch_configuration& configuration) -> std::optional<int> {
    if (configuration.mode == launch_mode::build_id) {
        fmt::print("{}\n", build_identity::id);
        return 0;
    }
    if (configuration.mode == launch_mode::help) {
        fmt::print("{}", launch_help());
        return 0;
    }
    const auto  notice  = [](const std::string& message) { fmt::print("{}\n", message); log_info("{}", message); };
    const auto& options = configuration.options;
    switch (configuration.mode) {
    case launch_mode::menu:
        return std::nullopt;
    case launch_mode::headless_simulate: {
        // Everything shares a 3 km/s drift so the physics origin must follow. Vessel 1 thrusts and
        // spins with a walker and a crate on its deck; vessels 2 and 3 collide.
        game_state            state(0xC0FFEE1234ULL);
        const glm::vec3       drift{3000, 0, 0};
        const glm::vec3       spin{0, 0.3f, 0};
        const glm::vec3       deck{1.0f, 1.8f, 0};
        const glm::vec3       crate_deck{-0.8f, 0.85f + k_cargo_crate_half_extent + 0.02f, 0};
        structure_rigid_group thruster{.revision = 2};
        thruster.parts.push_back({
            .id        = 2,
            .welded_to = 1,
            .kind      = part_kind::main_engine,
            .position  = {0, 0, 1.55f}
        });
        vessel_checkpoint scenario{.next_vessel = 4, .next_player = 5, .next_character_walker = 2, .next_cargo_crate = 2, .next_item = 2};
        scenario.vessels.push_back({
            .id               = 1,
            .owner            = 1,
            .credential       = {1, 1},
            .linear_velocity  = drift,
            .angular_velocity = spin,
            .group            = thruster
        });
        scenario.vessels.push_back({
            .id               = 2,
            .owner            = 3,
            .position         = {-2, 0,    30},
            .linear_velocity  = drift + glm::vec3{2,  0,    0 },
            .angular_velocity = {0,  0.5f, 0 }
        });
        scenario.vessels.push_back({
            .id               = 3,
            .owner            = 4,
            .position         = {6, 0,    30},
            .linear_velocity  = drift - glm::vec3{2, 0,    0 },
            .angular_velocity = {0, 1.0f, 0 }
        });
        scenario.character_walkers.push_back({
            .id              = 1,
            .owner           = 2,
            .credential      = {2, 2},
            .position        = glm::dvec3{deck},
            .linear_velocity = drift + glm::cross(spin, deck)
        });
        scenario.cargo_crates.push_back({.id               = 1,
                                         .position         = glm::dvec3{crate_deck},
                                         .linear_velocity  = drift + glm::cross(spin, crate_deck),
                                         .angular_velocity = spin});
        auto backpack = new_item_stack(item_kind::backpack, 1, 1);
        backpack.inventories[0].content.push_back(new_item_stack(item_kind::ration_pack, 1));
        scenario.cargo_crates.back().inventories = {{.content = {std::move(backpack), new_item_stack(item_kind::flour_sack, 1), new_item_stack(item_kind::ration_pack, 6)}}};
        state.restore_world(scenario, {});
        const auto pilot         = state.register_player(build_identity::id, {1, 1});
        const auto walker        = state.register_player(build_identity::id, {2, 2});
        const auto deck_position = [&] {
            const auto snapshot = state.vessels();
            return snapshot.character_walkers.front().carrier ? snapshot.character_walkers.front().carrier_position : glm::vec3{NAN};
        };
        const auto crate_position = [&] {
            const auto snapshot = state.vessels();
            return snapshot.cargo_crates.front().carrier ? snapshot.cargo_crates.front().carrier_position : glm::vec3{NAN};
        };
        // The walker puts on the backpack, fills it, then tries a sack too big for it.
        const inventory_address hold{
            {container_kind::cargo_crate, 1},
            0
        },
            back{{container_kind::character_walker, 1}, 0}, backpack_main{{container_kind::item, 1}, 0};
        const std::array<move_item_command, 3> moves{
            move_item_command{.character = 1, .source = hold, .stack = 0, .kind = item_kind::backpack,    .count = 1, .destination = back         },
            move_item_command{.character = 1, .source = hold, .stack = 1, .kind = item_kind::ration_pack, .count = 4, .destination = backpack_main},
            move_item_command{.character = 1, .source = hold, .stack = 0, .kind = item_kind::flour_sack,  .count = 1, .destination = backpack_main},
        };
        std::vector<command_status> move_results;
        uint64_t                    walker_sequence{};
        glm::vec3                   settled{NAN}, crate_settled{NAN};
        for (uint64_t tick = 0; tick < *options.headless_ticks; ++tick) {
            if (tick >= 30 && tick < 30 + moves.size())
                state.submit_command(walker, {++walker_sequence, moves[tick - 30]});
            state.submit_command(pilot, {
                                            tick + 1,
                                            control_vessel_command{1, 1.0f}
            });
            state.submit_command(walker, {
                                             ++walker_sequence,
                                             control_character_walker_command{.character = 1, .reference_epoch = 1}
            });
            gameplay_tick(state);
            for (const auto& result : state.take_command_results(walker))
                if (result.status != command_status::applied || result.request_sequence < walker_sequence)
                    move_results.push_back(result.status);
            if (tick == 60) {
                settled       = deck_position();
                crate_settled = crate_position();
            }
        }
        const auto snapshot = state.vessels();
        fmt::print("Headless simulation: {} ticks, state hash {:016x}, vessel 1 at {:.1f} m/s, walker carried by {} drifted {:.4f} m on deck, crate carried by {} drifted {:.4f} m, origin moving {:.1f} m/s, "
                   "{}-cell chunks, build {}\n",
                   state.tick_game_head(),
                   state.hash_state(),
                   glm::length(snapshot.vessels.front().linear_velocity),
                   snapshot.character_walkers.front().carrier,
                   glm::length(deck_position() - settled),
                   snapshot.cargo_crates.front().carrier,
                   glm::length(crate_position() - crate_settled),
                   glm::length(snapshot.groups_sim_physics.front().origin_velocity),
                   terrain_system::k_chunk_size_in_cells,
                   build_identity::id);
        const auto  mass_of = [](float base, const auto& actor) { return base + inventories_mass(*actor.inventories); };
        std::string results;
        for (const auto status : move_results)
            results += fmt::format("{}{}", results.empty() ? "" : ", ", static_cast<int>(status));
        fmt::print("Inventory: walker {:.1f} kg, crate {:.1f} kg, move results {} (applied {}, full {})\n", mass_of(k_character_walker_mass, snapshot.character_walkers.front()), mass_of(k_cargo_crate_mass, snapshot.cargo_crates.front()), results, static_cast<int>(command_status::applied), static_cast<int>(command_status::container_full));
        game_state restored(0xC0FFEE1234ULL);
        restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
        const auto before = state.vessels().character_walkers.front();
        gameplay_tick(state);
        gameplay_tick(restored);
        const auto expected = state.vessels().character_walkers.front(), actual = restored.vessels().character_walkers.front();
        fmt::print("Save round trip: walker carried by {}, deck offset {:.6f} m from the unsaved run, moved {:.6f} m on deck in one tick\n", actual.carrier, glm::length(actual.carrier_position - expected.carrier_position), glm::length(expected.carrier_position - before.carrier_position));
        const auto expected_crate = state.vessels().cargo_crates.front(), actual_crate = restored.vessels().cargo_crates.front();
        const auto same = [](const auto& a, const auto& b) { return serial::to_binary(*a.inventories) == serial::to_binary(*b.inventories); };
        fmt::print("Save round trip: crate carried by {}, deck offset {:.6f} m from the unsaved run, inventories {}\n", actual_crate.carrier, glm::length(actual_crate.carrier_position - expected_crate.carrier_position), same(actual, expected) && same(actual_crate, expected_crate) ? "equal" : "differ");
        return 0;
    }
    case launch_mode::create_saved_game:
        net::server_session::create_world(*options.create_saved_game_path, 0xC0FFEE1234ULL);
        notice("Saved game created.");
        return 0;
    case launch_mode::load_game:
#if RETRODRIVE_CLIENT
        return std::nullopt;
#else
        net::server_session::load_world(*options.load_game_path);
        notice("Saved game loaded.");
        return 0;
#endif
    case launch_mode::multiplayer_join:
#if RETRODRIVE_CLIENT
        return std::nullopt;
#else
        return run_network_loop(options, configuration.paths, false);
#endif
    case launch_mode::headless_server:
        return run_network_loop(options, configuration.paths, true);
    case launch_mode::build_id:
    case launch_mode::help:
        break;
    }
    throw std::logic_error("unhandled launch mode");
}
