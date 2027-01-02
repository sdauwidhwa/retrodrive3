#include "runtime/headless_simulate.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/biome.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_state.hpp"
#include "gameplay/orientation.hpp"
#include "gameplay/script_host.hpp"
#include "gameplay/wind.hpp"
#include "log/log.hpp"
#include "network/client_auth.hpp"
#include "network/host_status_query.hpp"
#include "network/session.hpp"
#include "runtime/build_compatibility.hpp"
#include "utils/defer.hpp"
#include "utils/deterministic_math.hpp"
#include "utils/platform_specific.hpp"
#include "utils/serial/binary.hpp"
#include "utils/serial/json.hpp"
#include <charconv>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fmt/std.h>
#include <fstream>
#include <ranges>

// Places every actor of a hand-built checkpoint in simulation group 1, framed at origin.
auto in_one_group_sim(vessel_checkpoint& scenario, glm::dvec3 origin = {}) -> void {
    scenario.next_group_sim = 2;
    scenario.groups_sim     = {
        {.id = 1, .origin = origin}
    };
    for (auto& v : scenario.vessels)
        v.group_sim = 1;
    for (auto& w : scenario.character_walkers)
        w.group_sim = 1;
}

// A view rolled past upside down levels in gravity without changing where it looks, pitch stops
// at the limit, roll works only in free space, and the body stands on gravity's up.
auto run_orientation_check() -> void {
    constexpr glm::vec3 forward_axis{0, 0, 1}, up_axis{0, 1, 0};
    const glm::vec3     gravity{0.6f, -9.7f, 0.4f};
    const auto          up        = -glm::normalize(gravity);
    const auto          degrees   = [](glm::vec3 a, glm::vec3 b) { return glm::degrees(deterministic_math::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b))); };
    const auto          elevation = [&](glm::quat view) { return glm::degrees(deterministic_math::asin(std::clamp(glm::dot(view * forward_axis, up), -1.0f, 1.0f))); };
    const auto          direction = glm::normalize(glm::vec3{0.3f, 0.35f, 1});
    auto                view      = deterministic_math::angle_axis(glm::radians(150.0f), direction) * view_toward(direction, up);
    for (int frame = 0; frame < 120; ++frame)
        view = level_view(view, gravity, world_engine_settings{}.tick_seconds());
    const auto  across = up - direction * glm::dot(up, direction);
    const float roll   = degrees(view * up_axis, glm::normalize(across));
    const float moved  = degrees(view * forward_axis, direction);

    auto raised = view_toward(glm::cross(up, glm::vec3{1, 0, 0}), up);
    for (int frame = 0; frame < 60; ++frame)
        raised = turn_view(raised, gravity, {0, 0.05f, 0});
    const auto rolled = [&](glm::vec3 pull) { return degrees(turn_view(raised, pull, {0, 0, 0.5f}) * up_axis, raised * up_axis); };

    const auto stance = stance_from_look(view, gravity);
    fmt::print("Orientation: after 2 s a view rolled 150 deg is {:.2f} deg from level, looking {:.2f} deg away; pitch stops at {:.1f} deg; "
               "roll 0.5 rad turns {:.1f} deg in free space, {:.1f} deg in gravity; stance {:.2f} deg off gravity's up, facing {:.1f} deg from the look across the ground; "
               "alignment {:.2f} / {:.2f} / {:.2f} at 0.5 / 1.25 / 2 m/s2\n",
               roll,
               moved,
               elevation(raised),
               rolled({}),
               rolled(gravity),
               degrees(stance * up_axis, up),
               degrees(stance * forward_axis, glm::normalize(view * forward_axis - up * glm::dot(view * forward_axis, up))),
               gravity_alignment({0, -0.5f, 0}),
               gravity_alignment({0, -1.25f, 0}),
               gravity_alignment({0, -2.0f, 0}));
}

auto           test_identity(uint8_t n) -> player_identity { return {player_public_key{n}, fmt::format("test{}", n)}; }
constexpr auto test_faction(faction_id n) -> faction_id { return k_first_player_faction + n - 1; }
// Players 1 to count, each alone in faction test_faction(n).
auto           add_test_players(vessel_checkpoint& scenario, uint8_t count) -> void {
    scenario.next_player  = std::max<uint64_t>(scenario.next_player, count + 1u);
    scenario.next_faction = test_faction(count + 1u);
    for (uint8_t n = 1; n <= count; ++n) {
        scenario.players.push_back({n, test_identity(n), test_faction(n)});
        scenario.factions.push_back({test_faction(n), fmt::format("test{}", n), {}});
    }
}

auto                                       frame_layout() -> structure_layout { return {.parts = {{.id = 1, .kind = *find_record_by_editor_name<structure_part_definition>(k_root_data_patch, "frame")}}}; }
// Checks that build without materials; the construction check builds from them.
constexpr world_game_rules                 k_free_construction{.wz_free_construction = true};
// The checks place vessels, characters and items where they need them.
constexpr player_game_control_mode_allowed k_debug_control_modes{.wz_debug_free_camera = true};

auto crate_layout() -> structure_layout { return {.parts = {{.id = 1, .kind = *find_record_by_editor_name<structure_part_definition>(k_root_data_patch, "cargo_crate")}}}; }

// Vessels 1 and 2 pass 8 m apart at a closing speed of 20 m/s while vessel 3 waits 100 km away,
// and a crate is spawned as a vessel another 100 km out. Serial and parallel stepping must hash equal.
auto run_group_sim_check(thread_pool& workers) -> void {
    const auto run = [&](thread_pool* p_workers) {
        game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes, {}, {}, k_free_construction);
        vessel_checkpoint scenario{.next_vessel = 4, .next_player = 4, .next_character_walker = 1, .next_item = 1, .next_group_sim = 4};
        scenario.groups_sim = {
            {.id = 1, .origin = {-200, 0, 0}  },
            {.id = 2, .origin = {200, 0, 8}   },
            {.id = 3, .origin = {100000, 0, 0}}
        };
        scenario.vessels.push_back({
            .id              = 1,
            .group_sim       = 1,
            .faction         = test_faction(1),
            .position        = {-200, 0, 0},
            .linear_velocity = {10,   0, 0},
            .layout          = frame_layout()
        });
        scenario.vessels.push_back({
            .id              = 2,
            .group_sim       = 2,
            .faction         = test_faction(2),
            .position        = {200, 0, 8},
            .linear_velocity = {-10, 0, 0},
            .layout          = frame_layout()
        });
        scenario.vessels.push_back({
            .id        = 3,
            .group_sim = 3,
            .faction   = test_faction(3),
            .position  = {100000, 0, 0},
            .layout    = frame_layout()
        });
        add_test_players(scenario, 3);
        state.restore_world(scenario, {});
        state.submit_command(state.register_player(test_identity(4)), {
                                                                          1,
                                                                          spawn_vessel_command{.position = {0, 0, 100000}, .part = crate_layout().parts.front()}
        });
        std::string counts;
        size_t      last{};
        for (int tick = 0; tick < 3600; ++tick) {
            gameplay_tick(state, p_workers);
            if (const auto count = state.vessels().groups_sim_tick.size(); count != last) {
                counts += fmt::format("{}{} at tick {}", counts.empty() ? "" : ", ", count, state.tick_game_head());
                last    = count;
            }
        }
        const auto snapshot = state.vessels();
        return std::tuple{state.hash_state(), counts, snapshot.vessels.size()};
    };
    const auto [serial_hash, counts, vessels]                     = run(nullptr);
    const auto [parallel_hash, parallel_counts, parallel_vessels] = run(&workers);
    fmt::print("Simulation groups: {}; {} vessels with a crate spawned 100 km out; serial {:016x}, parallel {:016x} ({})\n", counts, vessels, serial_hash, parallel_hash, serial_hash == parallel_hash && counts == parallel_counts ? "equal" : "DIFFER");
}

namespace {
template <class Record>
auto vanilla_named(std::string_view editor_name) -> catalog_index<Record> {
    if (const auto found = find_record_by_editor_name<Record>(k_root_data_patch, editor_name))
        return *found;
    throw std::runtime_error(fmt::format("{} has no record named {}", k_root_data_patch, editor_name));
}
auto part_named(std::string_view editor_name) -> part_kind { return vanilla_named<structure_part_definition>(editor_name); }
auto item_named(std::string_view editor_name) -> item_kind { return vanilla_named<item_definition>(editor_name); }

// An airship assembled with the builder's snapping: two hull sections on a frame, a
// bulkhead, propellers, control surfaces, a burner and an envelope.
// Welds parts the way the builder snaps them.
struct layout_welder {
    structure_layout layout = frame_layout();
    auto             weld(structure_part part) -> structure_part_id {
        part.id          = layout.revision + 1;
        const auto welds = weld_contacts(layout, part);
        if (welds.empty())
            throw std::logic_error(fmt::format("the layout refuses {}", part_definition(part.kind).name));
        layout.parts.push_back(part);
        layout.welds.insert(layout.welds.end(), welds.begin(), welds.end());
        ++layout.revision;
        return part.id;
    }
    auto snap(part_kind kind, structure_part_id target, size_t mount, int turns, std::vector<float> parameters = {}) -> structure_part_id {
        const auto& owner    = *std::ranges::find(layout.parts, target, &structure_part::id);
        const auto& theirs   = part_geometry_of(owner)->mounts.at(mount);
        const auto  position = owner.position + owner.rotation * theirs.position;
        const auto  normal   = owner.rotation * theirs.normal;
        const auto  mine     = part_geometry_of(kind, parameters)->mounts.front().normal;
        const auto  part     = snap_to_mount(layout, position + normal * 3.f, -normal, 20, {.kind = kind, .rotation = deterministic_math::angle_axis(turns * glm::half_pi<float>(), mine), .parameters = std::move(parameters)});
        const auto  id       = part ? weld(*part) : 0;
        if (!id || std::ranges::none_of(layout.welds, [&](const auto& w) { return w.ends[0].part == id && w.ends[1].part == target; }))
            throw std::logic_error(fmt::format("{} does not snap to part {} at {} {} {}", part_definition(kind).name, target, position.x, position.y, position.z));
        return id;
    }
    auto hull_on_frame() -> structure_part_id {
        return weld(place_on_surface({
                                         .part        = 1,
                                         .point       = {0, 0, 1},
                                         .normal      = {0, 0, 1},
                                         .face_center = {0, 0, 1}
        },
                                     {.kind = part_named("hull_section")},
                                     true));
    }
};

// Local gravity's reaction in a hall of two hull sections on a frame, in vertical velocities: a
// character dropped onto the floor, one jumping in place, and one walking out of the open end,
// where nothing carries it and its debt is paid. Only momentum the character arrives with may move
// the vessel once it rests.
auto run_carry_check(carry_model model, std::string_view label) -> void {
    layout_welder hall;
    hall.snap(part_named("hull_section"), hall.hull_on_frame(), 0, 0);
    constexpr double k_floor = -1.17 + 0.92;
    struct outcome {
        float     hall_falling{}, hall{};
        vessel_id carrier_outside{};
        double    outside{};
        float     momentum{}; // Of the hall and the walker together, upward.
    };
    const auto run = [&](glm::dvec3 walker_position, auto steer, int ticks) {
        game_state        state(1, false, k_debug_control_modes, model);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.vessels.push_back({.id      = 1,
                                    .faction = test_faction(1),
                                    .layout  = hall.layout});
        scenario.character_walkers.push_back({.id       = 1,
                                              .faction  = test_faction(1),
                                              .player   = 1,
                                              .position = walker_position});
        in_one_group_sim(scenario);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        outcome    out;
        for (int tick = 0; tick < ticks; ++tick) {
            const auto before = state.vessels();
            state.submit_command(player, {
                                             static_cast<uint64_t>(tick + 1),
                                             control_character_walker_command{.character = 1, .move = steer(tick, before), .reference_epoch = before.character_walkers.front().reference_epoch}
            });
            gameplay_tick(state);
            const auto after = state.vessels();
            if (tick >= 2 && tick < 12)
                out.hall_falling = std::abs(after.vessels[0].linear_velocity.y) > std::abs(out.hall_falling) ? after.vessels[0].linear_velocity.y : out.hall_falling;
        }
        const auto last     = state.vessels();
        out.hall            = last.vessels[0].linear_velocity.y;
        out.carrier_outside = last.character_walkers.front().carrier;
        out.outside         = last.character_walkers.front().position.z - last.vessels[0].position.z;
        float hall_mass{};
        for (const auto& part : hall.layout.parts)
            hall_mass += part_mass(part);
        out.momentum = hall_mass * last.vessels[0].linear_velocity.y + actor_definition_of(container_kind::character_walker).mass * last.character_walkers.front().linear_velocity.y;
        return out;
    };
    const auto drop  = run({0, k_floor + 0.3, 4}, [](int, const vessel_snapshot&) { return glm::vec3{}; }, 120);
    const auto jumps = run({0, k_floor, 4}, [](int tick, const vessel_snapshot&) { return glm::vec3{0, tick < 300 && tick % 60 == 0 ? 1.0f : 0.0f, 0}; }, 360);
    // Walks on the floor, then floats out without the backpack.
    const auto walk  = run({0, k_floor, 5.5}, [](int, const vessel_snapshot& snapshot) { return glm::vec3{0, 0, snapshot.character_walkers.front().grounded ? 1.0f : 0.0f}; }, 240);
    fmt::print("Carry ({}): dropped walker, hall {:+.1f} mm/s while it falls, {:+.1f} mm/s after; 5 s of jumps, hall {:+.1f} mm/s; walked out of the open end to {:.1f} m, carried by {}, "
               "hall {:+.1f} mm/s, upward momentum with the walker {:+.2f} kg m/s\n",
               label,
               drop.hall_falling * 1000,
               drop.hall * 1000,
               jumps.hall * 1000,
               walk.outside,
               walk.carrier_outside,
               walk.hall * 1000,
               walk.momentum);
}

auto airship_layout() -> structure_layout {
    layout_welder layout;
    const auto    weld   = [&](structure_part part) { return layout.weld(part); };
    const auto    snap   = [&](part_kind kind, structure_part_id target, size_t mount, int turns) { return layout.snap(kind, target, mount, turns); };
    auto&         welded = layout.layout;
    const auto    front  = layout.hull_on_frame();
    const auto    back   = snap(part_named("hull_section"), front, 0, 0);
    snap(part_named("hull_bulkhead"), back, 0, 0);
    snap(part_named("propeller_engine"), front, 2, 2);
    snap(part_named("propeller_engine"), front, 3, 2);
    snap(part_named("control_surface"), back, 2, 0);
    snap(part_named("control_surface"), back, 3, 0);
    const auto burner = snap(part_named("burner"), front, 4, 0);
    snap(part_named("control_surface"), back, 4, 0);
    const auto& lit      = *std::ranges::find(welded.parts, burner, &structure_part::id);
    const auto  top      = lit.position + lit.rotation * glm::vec3{0, 0, 0.64f};
    // Over the burner, raised until it clears the taller rudder behind it and rests on it.
    auto        envelope = place_on_surface({
                                                .part        = burner,
                                                .point       = top,
                                                .normal      = {0, 1, 0},
                                                .face_center = top
    },
                                            {.kind = part_named("gas_envelope")},
                                            true);
    while (weld_contacts(welded, envelope).empty() && envelope.position.y < top.y + 10)
        envelope.position.y += 0.002f;
    weld(envelope);
    const auto& aft   = *std::ranges::find(welded.parts, back, &structure_part::id);
    const auto  floor = aft.position + aft.rotation * glm::vec3{0, -1.17f, 0};
    weld(place_on_surface({
                              .part        = back,
                              .point       = floor,
                              .normal      = aft.rotation * glm::vec3{0, 1, 0},
                              .face_center = floor
    },
                          {.kind = part_named("helm")},
                          false));
    return welded;
}

// A 5 m corridor and a right-angle bend snapped onto a hull section, and a hull section on the far
// end: the corridor's mass against its walls' volume, lengths out of range refused, and the
// parameters through a save round trip.
auto run_corridor_check() -> void {
    layout_welder layout;
    const auto    hull     = layout.hull_on_frame();
    const auto    straight = layout.snap(part_named("straight_corridor"), hull, 0, 0, {5});
    const auto    bend     = layout.snap(part_named("bent_corridor"), straight, 0, 0, {90});
    const auto    far_hull = layout.snap(part_named("hull_section"), bend, 0, 0);
    const auto&   welded   = layout.layout;
    const auto    find     = [&](structure_part_id id) -> const structure_part& { return *std::ranges::find(welded.parts, id, &structure_part::id); };
    const auto&   corridor = find(straight);
    const auto    turn     = glm::degrees(deterministic_math::acos(std::clamp(glm::dot(find(hull).rotation * glm::vec3{0, 0, 1}, find(far_hull).rotation * glm::vec3{0, 0, 1}), -1.f, 1.f)));
    const auto    expected = part_definition(corridor.kind).density * 5 * (2 * 3 * 0.08f + 2 * 0.08f * (2.5f - 2 * 0.08f));
    const auto    refused  = [&](std::vector<float> parameters) {
        auto part       = corridor;
        part.id         = welded.revision + 1;
        part.parameters = std::move(parameters);
        return !can_weld(welded, part);
    };
    const auto restored = serial::from_binary<structure_layout>(serial::to_binary(welded));
    fmt::print("Corridors: {:.0f} kg for 5 m ({:.0f} expected); far hull section turned {:.1f}°, at {:.2f} {:.2f} {:.2f}; 20 m refused {}, no length refused {}; parameters after a save {}\n",
               part_mass(corridor),
               expected,
               turn,
               find(far_hull).position.x,
               find(far_hull).position.y,
               find(far_hull).position.z,
               refused({20}),
               refused({}),
               std::ranges::equal(restored.parts, welded.parts, {}, &structure_part::parameters, &structure_part::parameters) ? "kept" : "changed");
}

// Corridors fitted between two hull ends: a straight corridor and a bend solved against ones snapped
// in place, and a loop of bends from a hull section lying on its side, closed by a fitted corridor
// welded at both ends and kept through a save.
auto run_fit_check() -> void {
    const auto meeting = [](const structure_layout& layout, structure_part_id id, structure_part_id other) {
        const auto& owner = *std::ranges::find(layout.parts, other, &structure_part::id);
        for (uint16_t i = 0; const auto mount = find_mount(layout, {id, i}); ++i)
            if (std::ranges::any_of(part_geometry_of(owner)->mounts, [&](const auto& theirs) { return glm::distance(mount->position, owner.position + owner.rotation * theirs.position) < 0.01f; }))
                return *mount;
        throw std::logic_error("the parts do not meet");
    };
    const auto off = [](const structure_part& fitted, const structure_part& snapped) {
        const auto ends = [](const structure_part& part, size_t i) { return part.position + part.rotation * part_geometry_of(part)->mounts[i].position; };
        return std::min(std::max(glm::distance(ends(fitted, 0), ends(snapped, 0)), glm::distance(ends(fitted, 1), ends(snapped, 1))), std::max(glm::distance(ends(fitted, 0), ends(snapped, 1)), glm::distance(ends(fitted, 1), ends(snapped, 0))));
    };
    layout_welder chain;
    const auto    hull            = chain.hull_on_frame();
    const auto    straight        = chain.snap(part_named("straight_corridor"), hull, 0, 0, {5});
    const auto    bend            = chain.snap(part_named("bent_corridor"), straight, 0, 0, {90});
    const auto    far_hull        = chain.snap(part_named("hull_section"), bend, 0, 0);
    const auto&   built           = chain.layout;
    const auto    find            = [&](structure_part_id id) -> const structure_part& { return *std::ranges::find(built.parts, id, &structure_part::id); };
    const auto    fitted_straight = fit_between_mounts({.kind = part_named("straight_corridor"), .parameters = {1}}, meeting(built, hull, straight), meeting(built, bend, straight));
    const auto    fitted_bend     = fit_between_mounts({.kind = part_named("bent_corridor"), .parameters = {5}}, meeting(built, straight, bend), meeting(built, far_hull, bend));
    // How upright a bend fitted from a level end turning a right angle to one side comes out.
    const auto    upright         = [](float side) {
        const auto bend = fit_between_mounts({
                                                 .kind       = part_named("bent_corridor"),
                                                 .parameters = {5}
        },
                                             {.normal = {0, 0, 1}, .up = {0, 1, 0}},
                                             {.position = {side * 3, 0, 3}, .normal = {-side, 0, 0}, .up = {0, 1, 0}});
        return bend ? glm::dot(bend->rotation * glm::vec3{0, 1, 0}, glm::vec3{0, 1, 0}) : 0.f;
    };

    layout_welder loop;
    const auto    side     = loop.weld(place_on_surface({
                                                            .part        = 1,
                                                            .point       = {0, 0, 1},
                                                            .normal      = {0, 0, 1},
                                                            .face_center = {0, 0, 1}
    },
                                                        {.kind = part_named("hull_section"), .rotation = deterministic_math::angle_axis(glm::half_pi<float>(), glm::vec3{0, 1, 0})},
                                                        true));
    const auto    first    = loop.snap(part_named("bent_corridor"), side, 0, 0, {90});
    const auto    second   = loop.snap(part_named("bent_corridor"), side, 1, 2, {90});
    const auto    open_end = [&](structure_part_id id) {
        const auto pose    = *find_mount(loop.layout, {id, 0});
        const bool wz_free = std::ranges::count_if(loop.layout.parts, [&](const auto& part) { return std::ranges::any_of(part_geometry_of(part)->mounts, [&](const auto& mount) { return glm::distance(part.position + part.rotation * mount.position, pose.position) < 0.01f; }); }) == 1;
        return structure_mount{id, static_cast<uint16_t>(wz_free ? 0 : 1)};
    };
    const auto                  third   = loop.snap(part_named("bent_corridor"), first, open_end(first).mount, 0, {90});
    const auto                  fourth  = loop.snap(part_named("bent_corridor"), second, open_end(second).mount, 0, {90});
    const auto                  closing = fit_between_mounts({.kind = part_named("straight_corridor"), .parameters = {1}}, *find_mount(loop.layout, open_end(third)), *find_mount(loop.layout, open_end(fourth)));
    std::vector<structure_weld> welds;
    if (closing) {
        auto part = *closing;
        part.id   = loop.layout.revision + 1;
        welds     = weld_contacts(loop.layout, part);
    }
    const bool wz_both = std::ranges::any_of(welds, [&](const auto& weld) { return weld.ends[1].part == third; }) && std::ranges::any_of(welds, [&](const auto& weld) { return weld.ends[1].part == fourth; });
    if (closing)
        loop.weld(*closing);
    const auto restored = serial::from_binary<structure_layout>(serial::to_binary(loop.layout));
    fmt::print("Fitting: a straight corridor between a hull section and a bend {:.2f} m, {:.3f} m from the snapped one; a bend onto the far hull section {:.1f}°, {:.3f} m off; "
               "bends fitted to either side upright {:.2f} and {:.2f}; a loop of four bends closed by a {:.2f} m corridor welded to both ends {}, kept through a save {}\n",
               fitted_straight ? fitted_straight->parameters.front() : 0.f,
               fitted_straight ? off(*fitted_straight, find(straight)) : INFINITY,
               fitted_bend ? fitted_bend->parameters.front() : 0.f,
               fitted_bend ? off(*fitted_bend, find(bend)) : INFINITY,
               upright(1),
               upright(-1),
               closing ? closing->parameters.front() : 0.f,
               wz_both,
               valid_welds(restored) && restored.welds == loop.layout.welds);
}

// Characters in compartments: one in a hull section, one in a hull section rolled a quarter turn
// on the far side of a hinge the motor turns to 45 degrees, and one just outside a hull wall.
auto run_compartment_check() -> void {
    layout_welder     layout;
    const auto        first_hull = layout.hull_on_frame();
    const auto        hinge      = layout.snap(part_named("hinged_corridor"), first_hull, 0, 0, {0});
    const auto        rolled     = layout.snap(part_named("hull_section"), hinge, 1, 1);
    const auto&       built      = *std::ranges::find(layout.layout.parts, rolled, &structure_part::id);
    const auto        floor      = [](const structure_part& part) { return part.position + part.rotation * glm::vec3{0, -1.17f + 0.92f, 0}; };
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 4, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = layout.layout, .bodies = {{}}, .hinges = {{hinge, 45}}});
    for (const auto& [id, position] : {
             std::pair{character_walker_id{1}, glm::dvec3{floor(*std::ranges::find(layout.layout.parts, first_hull, &structure_part::id))}},
             std::pair{character_walker_id{2}, glm::dvec3{floor(built)}                                                                   },
             std::pair{character_walker_id{3}, glm::dvec3{2.4, 0, 2.5}                                                                    }
    })
        scenario.character_walkers.push_back({.id = id, .faction = test_faction(1), .player = 1, .position = position});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    glm::vec3  settled{};
    glm::dvec3 world_settled{};
    for (int tick = 0; tick < 240; ++tick) {
        gameplay_tick(state);
        if (tick == 10) {
            settled       = state.vessels().character_walkers[1].carrier_position;
            world_settled = state.vessels().character_walkers[1].position;
        }
    }
    const auto  snapshot = state.vessels();
    const auto& walkers  = snapshot.character_walkers;
    const auto  down     = [](const character_walker_state& walker) { return glm::normalize(walker.gravity); };
    fmt::print("Compartments: in the hull section carried by body {}, down {:.2f}; in the rolled one past the hinge carried by body {}, down along its floor {:.3f}, grounded {}, moved {:.3f} m on its floor "
               "and {:.2f} m with it while the hinge turned; 0.9 m outside a wall carried by {}\n",
               walkers[0].carrier_body,
               glm::dot(down(walkers[0]), glm::vec3{0, -1, 0}),
               walkers[1].carrier_body,
               glm::dot(down(walkers[1]), built.rotation * glm::vec3{0, -1, 0}),
               walkers[1].grounded,
               glm::distance(walkers[1].carrier_position, settled),
               glm::distance(walkers[1].position, world_settled),
               walkers[2].carrier);
}

// A hull section on a hinged corridor on a hull: two bodies, or one when built rigid. The motor
// turns the far body to a saved target of 45 degrees; a hull section welded onto the turned body
// by its pose as it stands is stored as built; removing the hinge is refused while the far body
// hangs from it; and the bodies and target survive a save round trip.
auto run_hinge_check() -> void {
    layout_welder layout;
    const auto    hull                                                   = layout.hull_on_frame();
    const auto    hinge                                                  = layout.snap(part_named("hinged_corridor"), hull, 0, 0, {0});
    const auto    far_hull                                               = layout.snap(part_named("hull_section"), hinge, 1, 0);
    auto          rigid                                                  = layout.layout;
    std::ranges::find(rigid.parts, hinge, &structure_part::id)->wz_rigid = true;
    const auto        bodies                                             = map_structure_bodies(layout.layout);
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes, {}, {}, k_free_construction);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = layout.layout, .bodies = {{}}, .hinges = {{hinge, 45}}});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    for (int tick = 0; tick < 180; ++tick)
        gameplay_tick(state);
    const auto angle_of = [&](const vessel_state& vessel) {
        const auto inverse = glm::conjugate(vessel.rotation);
        const auto part    = *std::ranges::find(vessel.layout->parts, hinge, &structure_part::id);
        return hinge_angle(part, {}, {inverse * glm::vec3{vessel.bodies.front().position - vessel.position}, glm::normalize(inverse * vessel.bodies.front().rotation)});
    };
    const auto                    turned = state.vessels().vessels.front();
    // Onto the turned far hull section's free end, found in the layout as it stands.
    const auto&                   posed  = *turned.posed;
    std::optional<structure_part> onto;
    const auto&                   owner = *std::ranges::find(posed.parts, far_hull, &structure_part::id);
    for (const auto& mount : part_geometry_of(owner)->mounts) {
        const auto position  = owner.position + owner.rotation * mount.position;
        const auto normal    = owner.rotation * mount.normal;
        auto       candidate = snap_to_mount(posed, position + normal * 3.f, -normal, 20, {.kind = part_named("hull_section")});
        if (candidate)
            candidate->id = posed.revision + 1;
        if (candidate && std::ranges::any_of(weld_contacts(posed, *candidate), [&](const auto& weld) { return weld.ends[1].part == far_hull; }))
            onto = candidate;
    }
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    if (onto)
        onto->id = 0;
    const auto welded  = onto ? run(weld_part_command{1, turned.layout_revision, *onto}) : command_status::count;
    const auto grown   = state.vessels().vessels.front();
    const auto added   = grown.layout->parts.back();
    const auto as_far  = *std::ranges::find(grown.layout->parts, far_hull, &structure_part::id);
    const auto removed = run(remove_part_command{1, grown.layout_revision, hinge});
    game_state restored(0xC0FFEE1234ULL, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto again = restored.vessels().vessels.front();
    fmt::print("Hinges: {} bodies, {} built rigid; after 3 s the far body turned {:.1f}° toward a saved 45°; a hull section welded onto it: result {}, {:.2f} m from the far hull section as built, {} bodies; "
               "removing the hinge: result {}; after a save {} bodies, target {:g}°, turned {:.1f}° (applied {}, part required {})\n",
               bodies.count,
               map_structure_bodies(rigid).count,
               angle_of(turned),
               static_cast<int>(welded),
               glm::distance(added.position, as_far.position),
               map_structure_bodies(*grown.layout).count,
               static_cast<int>(removed),
               again.bodies.size() + 1,
               again.hinges.empty() ? 0.f : again.hinges.front().target,
               angle_of(again),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::part_required));
}

// A character on the hinged corridor's Hinge lever holds seat axis 1 for 1 s, turning the hinge's
// target from 45 degrees at the seat kind's rate, then lets go.
auto run_hinge_seat_check() -> void {
    layout_welder layout;
    const auto    hull  = layout.hull_on_frame();
    const auto    hinge = layout.snap(part_named("hinged_corridor"), hull, 0, 0, {0});
    layout.snap(part_named("hull_section"), hinge, 1, 0);
    const auto        handle = *seat_position(*std::ranges::find(layout.layout.parts, hinge, &structure_part::id), 0);
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = layout.layout, .bodies = {{}}, .hinges = {{hinge, 45}}});
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = glm::dvec3{handle}});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    state.submit_command(player, {
                                     ++sequence,
                                     take_seat_command{.character = 1, .vessel = 1, .part = hinge}
    });
    gameplay_tick(state);
    const auto seated = state.take_command_results(player).back().status;
    const auto target = [&] {
        const auto vessels = state.vessels();
        return vessels.vessels.front().hinges.empty() ? 0.f : vessels.vessels.front().hinges.front().target;
    };
    for (int tick = 0; tick < 60; ++tick) {
        state.submit_command(player, {
                                         ++sequence,
                                         control_character_walker_command{.character = 1, .seat_inputs = {.axes = {1, 0, 0, 0}}}
        });
        gameplay_tick(state);
    }
    const auto held = target();
    for (int tick = 0; tick < 30; ++tick) {
        state.submit_command(player, {++sequence, control_character_walker_command{.character = 1}});
        gameplay_tick(state);
    }
    fmt::print("Hinge seat: taking the Hinge lever: result {}; holding Turn for 1 s moved the target from 45° to {:.1f}°, {:.1f}° after letting go for 0.5 s\n", static_cast<int>(seated), held, target());
}

// A hand crank, a flywheel and a clockwork spring in a row on a hull floor, joined by light shafts:
// a character at the crank holds Crank for 3 s, spinning the flywheel and winding the spring, then
// lets go for 2 s while the spring turns the flywheel back; the speeds and winds survive a save.
auto run_shaft_drive_check() -> void {
    layout_welder layout;
    const auto    hull     = layout.hull_on_frame();
    const auto    floor    = std::ranges::find(layout.layout.parts, hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
    const auto    on_floor = [&](std::string_view id, glm::vec3 offset, glm::quat rotation) {
        const auto point = floor + offset;
        return layout.weld(place_on_surface({
                                                .part        = hull,
                                                .point       = point,
                                                .normal      = {0, 1, 0},
                                                .face_center = point
        },
                                            {.kind = part_named(id), .rotation = rotation},
                                            false));
    };
    const auto                 crank    = on_floor("hand_crank", {0, 0, 0.6f}, {1, 0, 0, 0});
    const auto                 flywheel = on_floor("flywheel", {0, 0, -0.4f}, {1, 0, 0, 0});
    const auto                 spring   = on_floor("clockwork_spring", {0, 0, -1.2f}, {0, 0, 1, 0});
    const structure_connection driven{
        {{{crank, 0}, {flywheel, 1}}}},
        wound{{{{flywheel, 0}, {spring, 0}}}};
    const auto problem = [&](const structure_connection& c) {
        const auto found = check_connection(layout.layout, c, world_engine_settings{}.connections_per_vessel);
        return found == connection_problem::none ? std::string_view{"allowed"} : connection_problem_text(found);
    };
    const auto problems = fmt::format("{}, {}", problem(driven), problem(wound));
    layout.layout.connections.push_back(driven);
    layout.layout.connections.push_back(wound);
    const auto        handle = *seat_position(*std::ranges::find(layout.layout.parts, crank, &structure_part::id), 0);
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = layout.layout});
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = glm::dvec3{handle + glm::vec3{0, 0.5f, 0.3f}}});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    state.submit_command(player, {
                                     ++sequence,
                                     take_seat_command{.character = 1, .vessel = 1, .part = crank}
    });
    gameplay_tick(state);
    const auto seated        = state.take_command_results(player).back().status;
    const auto transmissions = shaft_transmissions(layout.layout);
    const auto reading       = [&](const vessel_state& vessel) {
        const auto wind = vessel.shafts.winds.empty() ? 0.0f : vessel.shafts.winds.front().angle;
        return fmt::format("flywheel {:.2f} rad/s, spring wound {:.2f} rad", rotor_speed(*vessel.layout, vessel.shafts, flywheel).value_or(0), wind);
    };
    for (int tick = 0; tick < 180; ++tick) {
        state.submit_command(player, {
                                         ++sequence,
                                         control_character_walker_command{.character = 1, .seat_inputs = {.axes = {1, 0, 0, 0}}}
        });
        gameplay_tick(state);
    }
    const auto held = reading(state.vessels().vessels.front());
    for (int tick = 0; tick < 120; ++tick) {
        state.submit_command(player, {++sequence, control_character_walker_command{.character = 1}});
        gameplay_tick(state);
    }
    const auto let_go = state.vessels().vessels.front();
    game_state restored(0xC0FFEE1234ULL, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    state.take_command_results(player);
    state.submit_command(player, {
                                     ++sequence,
                                     remove_part_command{1, state.vessels().vessels.front().layout_revision, crank}
    });
    gameplay_tick(state);
    const auto without_crank = state.take_command_results(player).back().status;
    fmt::print("Shaft drive: {} transmission(s), jammed {}, inertia {:.2f} kg·m², shafts {}; taking the Hand crank: result {}; holding Crank for 3 s: {}; let go for 2 s: {}; after a save {}; removing the crank: result {}, {}\n",
               transmissions.size(),
               !transmissions.empty() && transmissions.front().wz_jammed,
               transmissions.empty() ? 0.0f : transmissions.front().inertia,
               problems,
               static_cast<int>(seated),
               held,
               reading(let_go),
               restored.vessels().vessels.front().shafts == let_go.shafts ? "equal" : "differ",
               static_cast<int>(without_crank),
               reading(state.vessels().vessels.front()));
}


// A lathe on a hull floor with 7 shards staged for bearings. Crafting its recipe by hand and choosing
// the press's are refused; unmanned it does nothing, manned it stays still until its operator holds
// Crank, which makes 2 bearings per run; a save keeps the work done; with the shards gone it stops;
// and a tool kit crafted beside it may use none of what it holds.
auto run_crafting_machine_check() -> void {
    layout_welder     layout;
    const auto        hull  = layout.hull_on_frame();
    const auto        floor = std::ranges::find(layout.layout.parts, hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
    const auto        lathe = layout.weld(place_on_surface({
                                                               .part        = hull,
                                                               .point       = floor,
                                                               .normal      = {0, 1, 0},
                                                               .face_center = floor
    },
                                                           {.kind = part_named("lathe")},
                                                           false));
    const auto        metal = item_named("white_metal_shards"), bearing = item_named("white_metal_bearing");
    const auto        handle = *seat_position(*std::ranges::find(layout.layout.parts, lathe, &structure_part::id), 0);
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = layout.layout});
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = glm::dvec3{handle + glm::vec3{0, 0.3f, 0.3f}}});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return static_cast<int>(results.empty() ? command_status::count : results.back().status);
    };
    const auto work = [&](int ticks, float crank) {
        for (int tick = 0; tick < ticks; ++tick)
            run(control_character_walker_command{.character = 1, .seat_inputs = {.axes = {crank, 0, 0, 0}}});
    };
    const auto reading = [&](const game_state& from) {
        const auto  vessel = from.vessels().vessels.front();
        const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, lathe) : nullptr;
        const auto  held   = [&](size_t index, item_kind kind) { return p_held ? inventory_loose_count({p_held->inventories[index]}, kind) : 0; };
        return fmt::format("{} shards, {} bearings, {:.0f} J at {:.2f} rad/s", held(0, metal), held(1, bearing), vessel.crafting_machines.empty() ? 0.0f : vessel.crafting_machines.front().work, rotor_speed(*vessel.layout, vessel.shafts, lathe).value_or(0));
    };
    const auto       recipe = [](std::string_view name) { return vanilla_named<recipe_definition>(name); };
    const auto       choose = [&](std::string_view name) { return run(set_machine_recipe_command{.character = 1, .vessel = 1, .part = lathe, .recipe = recipe(name)}); };
    std::vector<int> v_results{
        run(spawn_item_command{.destination = {{container_kind::vessel_part, 1, lathe}, 0}, .kind = metal, .count = 7}
        ),
        run(craft_recipe_command{.character = 1, .recipe = recipe("white_metal_bearing")}
        ),
        choose("white_metal_case"),
        choose("white_metal_bearing"),
    };
    work(60, 0);
    const auto unmanned = reading(state);
    v_results.push_back(run(take_seat_command{.character = 1, .vessel = 1, .part = lathe}));
    work(60, 0);
    const auto idle = reading(state);
    work(2400, 1);
    const auto cranked = reading(state);
    game_state restored(0xC0FFEE1234ULL, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto reloaded = reading(restored);
    v_results.push_back(run(craft_recipe_command{.character = 1, .recipe = recipe("tool_kit")}));
    work(12000, 1);
    const auto spent = reading(state);
    fmt::print("Crafting machine: staging shards, its recipe by hand, the press's, its own, its seat: results {} (want {}, {}, {}, {}, {}; then a tool kit from what it holds {}); unmanned: {}; idle: {}; cranked 40 s: {}; after a save: {}; cranked 200 s more: {}\n",
               fmt::join(v_results, ", "),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::no_crafting_environment),
               static_cast<int>(command_status::no_crafting_environment),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::missing_materials),
               unmanned,
               idle,
               cranked,
               reloaded == cranked ? "equal" : reloaded,
               spent);
}

// A vessel started from a hull section rather than a frame and grown with weld commands: after
// each layout change its origin is body 0's centre of mass and its parts are where free fall
// takes them; hull sections beyond a hinged corridor outweigh the near side and move body 0 there;
// removing the hinge is refused; and removing the parts one by one deletes the vessel with the last.
auto run_start_check() -> void {
    constexpr uint64_t k_seed = 0xC0FFEE1234ULL;
    game_state         state(k_seed, false, k_debug_control_modes, {}, {}, k_free_construction);
    vessel_checkpoint  scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const auto vessel = [&] { return state.vessels().vessels.front(); };
    const auto world  = [](const vessel_state& v, structure_part_id id) { return v.position + glm::dvec3{v.rotation * std::ranges::find(v.posed->parts, id, &structure_part::id)->position}; };
    float      off_center{}, off_fall{};
    // Where a part would be after one more tick of free fall from the vessel as it was.
    const auto track = [&](const vessel_state& before, const vessel_state& after, structure_part_id id) {
        const auto gravity = glm::dvec3{terrain_system::environment_at(k_seed, before.position).gravity};
        const auto dt      = static_cast<double>(state.engine.tick_seconds());
        const auto fallen  = world(before, id) + (glm::dvec3{before.linear_velocity} + gravity * dt) * dt;
        auto       copy    = *after.layout;
        off_center         = std::max(off_center, glm::length(recenter_structure(copy)));
        off_fall           = std::max(off_fall, static_cast<float>(glm::distance(world(after, id), fallen)));
    };
    const glm::dvec3 where{0, 100000, 0};
    const auto       turned  = deterministic_math::angle_axis(0.5f, glm::vec3{0, 1, 0});
    const auto       started = run(spawn_vessel_command{.position = where, .rotation = turned, .part = {.kind = part_named("hull_section")}});
    if (state.vessels().vessels.empty())
        throw std::logic_error("the vessel was not started");
    const auto first = vessel().layout->parts.front().id;
    {
        auto copy  = *vessel().layout;
        off_center = glm::length(recenter_structure(copy));
    }
    const auto spawned_off = glm::distance(world(vessel(), first), where);
    // Welds onto a free end of the target part as the builder snaps.
    const auto weld        = [&](part_kind kind, structure_part_id target, std::vector<float> parameters = {}) {
        const auto  before = vessel();
        const auto& owner  = *std::ranges::find(before.posed->parts, target, &structure_part::id);
        for (const auto& mount : part_geometry_of(owner)->mounts) {
            const auto position = owner.position + owner.rotation * mount.position;
            const auto normal   = owner.rotation * mount.normal;
            auto       part     = snap_to_mount(*before.posed, position + normal * 3.f, -normal, 20, {.kind = kind, .parameters = parameters});
            if (!part)
                continue;
            part->id = before.layout_revision + 1;
            if (std::ranges::none_of(weld_contacts(*before.posed, *part), [&](const auto& w) { return w.ends[1].part == target; }))
                continue;
            part->id = 0;
            if (run(weld_part_command{before.id, before.layout_revision, *part}) != command_status::applied)
                throw std::logic_error(fmt::format("{} was refused", part_definition(kind).name));
            track(before, vessel(), first);
            return vessel().layout->parts.back().id;
        }
        throw std::logic_error(fmt::format("{} has no free end for {}", target, part_definition(kind).name));
    };
    const auto       corridor    = weld(part_named("straight_corridor"), first, {1});
    const auto       hinge       = weld(part_named("hinged_corridor"), corridor, {0});
    const auto       middle_hull = weld(part_named("hull_section"), hinge);
    const auto       end_hull    = weld(part_named("hull_section"), middle_hull);
    const auto       grown       = vessel();
    const auto       bodies      = map_structure_bodies(*grown.layout);
    const bool       wz_moved    = bodies.count == 2 && bodies.body_of(end_hull) == 0 && bodies.body_of(first) == 1;
    const auto       refused     = run(remove_part_command{grown.id, grown.layout_revision, hinge});
    std::vector<int> v_removed;
    for (const auto id : {end_hull, middle_hull, hinge, corridor, first})
        v_removed.push_back(static_cast<int>(run(remove_part_command{vessel().id, vessel().layout_revision, id})));
    fmt::print("Starting: a hull section started a vessel (result {}) {:.3f} m from where asked; after each weld the origin was at most {:.4f} m from body 0's centre of mass and the first hull section {:.4f} m "
               "from where free fall takes it; hull sections past a hinge took body 0: {}; removing the hinge: result {}; removing the parts one by one: results {}, vessels left {}\n",
               static_cast<int>(started),
               spawned_off,
               off_center,
               off_fall,
               wz_moved,
               static_cast<int>(refused),
               fmt::join(v_removed, ", "),
               state.vessels().vessels.size());
}

// A foundation laid on the ground at a link surface becomes a building that never moves: with a
// hull section welded on, beside a falling vessel, through a save and with the ground dug out from
// under it, until removing the foundation frees the hull to fall.
auto run_foundation_check(uint64_t seed) -> void {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    const auto  solid  = [&](glm::dvec3 point) { return terrain_system::generated_signed_distance(seed, point, 0) < 0; };
    double      radius = 0;
    while (radius < 40000 && solid(axis + out * radius))
        radius += 1;
    const auto surface = axis + out * radius;
    const auto up      = -glm::normalize(terrain_system::environment_at(seed, surface).gravity);
    double     drop    = 0;
    while (drop < 50 && !solid(surface - up * drop))
        drop += 0.01;
    const auto        ground = surface - up * drop;
    const auto        turn   = view_toward(glm::vec3{along}, glm::vec3{up});
    game_state        state(seed, false, k_debug_control_modes, {}, {}, k_free_construction);
    vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const auto foundation = part_named("foundation");
    const auto in_air     = run(spawn_vessel_command{.position = ground + up * 5.3, .rotation = turn, .part = {.kind = foundation}});
    const auto laid       = run(spawn_vessel_command{.position = ground + up * 0.3, .rotation = turn, .part = {.kind = foundation}});
    if (state.vessels().vessels.size() != 1)
        throw std::logic_error("the foundation was not laid");
    const auto building = state.vessels().vessels.front().id;
    const auto find     = [&](vessel_id id) {
        const auto vessels = state.vessels().vessels;
        return *std::ranges::find(vessels, id, &vessel_state::id);
    };
    const auto world       = [](const vessel_state& v, structure_part_id id) { return v.position + glm::dvec3{v.rotation * std::ranges::find(v.posed->parts, id, &structure_part::id)->position}; };
    const auto slab        = find(building).layout->parts.front().id;
    const auto laid_at     = world(find(building), slab);
    // Welds onto whatever the vessel shows straight down from above its origin.
    const auto weld_on_top = [&](vessel_id id, part_kind kind) {
        const auto v   = find(id);
        const auto hit = pick_structure(*v.posed, glm::conjugate(v.rotation) * glm::vec3{up} * 30.f, glm::conjugate(v.rotation) * -glm::vec3{up}, 60);
        if (!hit)
            throw std::logic_error("nothing to weld onto");
        return run(weld_part_command{v.id, v.layout_revision, place_on_surface(*hit, {.kind = kind}, true)});
    };
    const auto hulled = weld_on_top(building, part_named("hull_section"));
    const auto side   = glm::dvec3{glm::cross(glm::vec3{up}, glm::vec3{along})};
    run(spawn_vessel_command{.position = ground + up * 50.0 + side * 30.0, .rotation = turn, .part = {.kind = part_named("frame")}});
    const auto block   = state.vessels().vessels.back().id;
    const auto stacked = weld_on_top(block, foundation);
    run(remove_part_command{block, find(block).layout_revision, find(block).layout->parts.front().id});
    const auto vessels_after_block = state.vessels().vessels.size();
    const auto hull                = find(building).layout->parts.back().id;
    const auto welded_off          = glm::distance(world(find(building), slab), laid_at);
    const auto falling             = run(spawn_vessel_command{.position = ground + up * 12.0 + side * 10.0, .rotation = turn, .part = {.kind = part_named("hull_section")}});
    for (int tick = 0; tick < 300; ++tick)
        gameplay_tick(state);
    const auto rested      = state.vessels();
    const auto other       = std::ranges::find_if(rested.vessels, [&](const auto& v) { return v.id != building; });
    const auto rested_off  = glm::distance(world(find(building), slab), laid_at);
    const auto other_speed = other != rested.vessels.end() ? glm::length(other->linear_velocity) : -1.f;
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    for (int tick = 0; tick < 120; ++tick)
        gameplay_tick(restored);
    const auto restored_vessels = restored.vessels().vessels;
    const auto saved            = *std::ranges::find(restored_vessels, building, &vessel_state::id);
    const auto saved_off        = glm::distance(world(saved, slab), laid_at);
    const auto dug              = run(extract_terrain_command{.center = ground - up * 1.0, .radius = 3.0});
    for (int tick = 0; tick < 120; ++tick)
        gameplay_tick(state);
    const auto dug_off = glm::distance(world(find(building), slab), laid_at);
    const auto hull_at = world(find(building), hull);
    const auto removed = run(remove_part_command{building, find(building).layout_revision, slab});
    for (int tick = 0; tick < 60; ++tick)
        gameplay_tick(state);
    const auto hull_fell = glm::dot(hull_at - world(find(building), hull), glm::dvec3{up});
    fmt::print("Foundations: laid in the air result {}, on the ground result {}; a hull section welded on top result {}, a foundation on a block in the air result {}, vessels after removing the block {}; the slab moved {:.4f} m through the weld, "
               "{:.4f} m after 5 s beside a vessel that fell to {:.3f} m/s (result {}), {:.4f} m after a save, {:.4f} m with the ground dug out from under it (result {}); removing it: result {}, the hull fell {:.2f} m in 1 s\n",
               static_cast<int>(in_air),
               static_cast<int>(laid),
               static_cast<int>(hulled),
               static_cast<int>(stacked),
               vessels_after_block,
               welded_off,
               rested_off,
               other_speed,
               static_cast<int>(falling),
               saved_off,
               dug_off,
               static_cast<int>(dug),
               static_cast<int>(removed),
               hull_fell);
}

auto run_host_status_check(uint64_t seed, thread_pool& workers) -> void {
    net::server_session server(seed);
    server.name = "Status check";
    server.listen(0);
    const auto             endpoint = fmt::format("127.0.0.1:{}", server.port());
    net::host_status_query query(endpoint);
    const auto             deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!query.answer() && std::chrono::steady_clock::now() < deadline) {
        server.pump(workers);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    const auto*            answer = query.answer();
    net::host_status_query refused("127.0.0.1:1");
    while (!refused.answer())
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    fmt::print("Host status: {}; same build {}, world \"{}\", {} players; closed port: {}\n", answer ? answer->status ? "answered" : answer->problem : "no answer in 10 s", answer && answer->status && same_build(answer->status->build), answer && answer->status ? answer->status->world_name : "", answer && answer->status ? answer->status->players_connected : 0, refused.answer()->problem);
}

// Two TCP clients and the server chat: a player's line reaches everyone, a server broadcast too,
// joins are announced, a second line within half a second is refused, and empty text never leaves.
auto run_chat_check(uint64_t seed, thread_pool& workers) -> void {
    net::server_session server(seed);
    server.listen(0);
    const auto                  endpoint = fmt::format("127.0.0.1:{}", server.port());
    auto                        alice    = net::client_session::connect(endpoint, {.seed = {1}}, "alice");
    auto                        bob      = net::client_session::connect(endpoint, {.seed = {2}}, "bob");
    std::vector<net::chat_line> heard_alice, heard_bob;
    const auto                  pump_until = [&](auto done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            server.pump(workers);
            alice->pump(workers);
            bob->pump(workers);
            std::ranges::move(alice->take_chat_lines(), std::back_inserter(heard_alice));
            std::ranges::move(bob->take_chat_lines(), std::back_inserter(heard_bob));
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return done();
    };
    const auto heard = [](const std::vector<net::chat_line>& lines, std::string_view text, bool wz_server) {
        return std::ranges::any_of(lines, [&](const net::chat_line& line) { return line.text == text && (line.sender == 0) == wz_server; });
    };
    const bool wz_ready = pump_until([&] { return alice->ready() && bob->ready(); });
    if (!wz_ready) {
        fmt::print("Chat: clients not ready in 10 s\n");
        return;
    }
    alice->say("Hello from alice");
    alice->say("Too soon");
    server.broadcast("Server notice");
    pump_until([&] { return heard(heard_bob, "Hello from alice", false) && heard(heard_alice, "Hello from alice", false) && heard(heard_bob, "Server notice", true) && heard(heard_alice, "Server notice", true) && heard(heard_alice, "Wait a moment before saying more.", true); });
    bool wz_empty_refused{};
    try {
        bob->say("");
    } catch (const std::invalid_argument&) {
        wz_empty_refused = true;
    }
    const auto from_alice = std::ranges::find(heard_bob, std::string_view{"Hello from alice"}, &net::chat_line::text);
    fmt::print("Chat: bob heard alice {} (named {}), alice heard herself {}, both heard the server {}, a join announced {}, alice told to wait {}, bob never heard the refused line {}, empty text refused {}\n",
               from_alice != heard_bob.end(),
               from_alice != heard_bob.end() ? from_alice->sender_name : "",
               heard(heard_alice, "Hello from alice", false),
               heard(heard_alice, "Server notice", true) && heard(heard_bob, "Server notice", true),
               heard(heard_alice, "bob joined.", true) || heard(heard_bob, "alice joined.", true),
               heard(heard_alice, "Wait a moment before saying more.", true) && !heard(heard_bob, "Wait a moment before saying more.", true),
               !heard(heard_bob, "Too soon", false),
               wz_empty_refused);
}

// Scripts from both places, the SDK examples built beside the executables, invoked through chat: the
// data patch script_check carries hello and factions and asks read_factions for factions, which
// creating the world grants; the world's server_scripts folder holds them too, where factions is
// refused until permissions.json grants it, then allowed after the world loads again. One /hello
// runs both.
auto run_script_check(thread_pool& workers, const std::vector<std::filesystem::path>& data_directories) -> void {
    const auto root      = std::filesystem::temp_directory_path() / fmt::format("retrodrive-script-check-{}", process_run_id());
    const auto directory = root / "world";
    const auto patch     = root / "data" / "script_check";
    const auto scripts   = directory / "server_scripts";
    defer      cleanup{[&] {
        set_game_data_directories(data_directories);
        std::filesystem::remove_all(root);
    }};
    std::filesystem::create_directories(patch / "scripts");
    std::ofstream{patch / "manifest.json"} << R"({"display_name": "Script check", "dependencies": {}, "next_record_number": 1})";
    std::ofstream{patch / "scripts" / "permissions.json"} << R"({"factions": ["read_factions"]})";
    auto directories = data_directories;
    directories.push_back(root / "data");
    set_game_data_directories(directories);
    for (const auto* name : {"hello.wasm", "factions.wasm"})
        std::filesystem::copy_file(executable_directory() / "sdk_examples" / name, patch / "scripts" / name);
    const std::array<std::string, 1> chosen{"script_check"};
    net::server_session::create_world(directory, {.seed = 0xC0FFEE1234ULL}, load_game_content(new_game_load_order(chosen)));
    std::vector<std::string> granted;
    {
        std::ifstream stream(scripts / "permissions.json", std::ios::binary);
        for (const auto& [key, permissions] : serial::from_json<script_permissions>(std::string{std::istreambuf_iterator<char>(stream), {}}))
            granted.push_back(fmt::format("{} {}", key, fmt::join(permissions | std::views::transform(script_permission_name), " ")));
    }
    for (const auto* name : {"hello.wasm", "factions.wasm"})
        std::filesystem::copy_file(executable_directory() / "sdk_examples" / name, scripts / name);
    std::ofstream{scripts / "not_webassembly.wasm"} << "not webassembly";
    const auto converse = [&](net::server_session& server, std::span<const std::string_view> said) {
        server.listen(0);
        const auto                  endpoint = fmt::format("127.0.0.1:{}", server.port());
        auto                        alice    = net::client_session::connect(endpoint, {.seed = {1}}, "alice");
        auto                        bob      = net::client_session::connect(endpoint, {.seed = {2}}, "bob");
        std::vector<net::chat_line> heard_alice, heard_bob;
        const auto                  pump_for = [&](auto done, std::chrono::milliseconds duration) {
            const auto deadline = std::chrono::steady_clock::now() + duration;
            while (!done() && std::chrono::steady_clock::now() < deadline) {
                server.pump(workers);
                alice->pump(workers);
                bob->pump(workers);
                std::ranges::move(alice->take_chat_lines(), std::back_inserter(heard_alice));
                std::ranges::move(bob->take_chat_lines(), std::back_inserter(heard_bob));
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
        };
        pump_for([&] { return alice->ready() && bob->ready(); }, std::chrono::seconds{10});
        for (const auto text : said) {
            alice->say(std::string{text});
            pump_for([] { return false; }, std::chrono::milliseconds{600});
        }
        const auto server_lines = [](const std::vector<net::chat_line>& lines) {
            return lines | std::views::filter([](const net::chat_line& line) { return line.sender == 0 && !line.text.ends_with(" joined."); }) | std::views::transform(&net::chat_line::text) | std::ranges::to<std::vector>();
        };
        return std::pair{server_lines(heard_alice), server_lines(heard_bob)};
    };
    auto                                      first_load = net::server_session::load_world(directory);
    constexpr std::array<std::string_view, 5> first{"/", "/hello", "/hello the world", "/factions", "/nope"};
    const auto [alice_before, bob_before] = converse(*first_load, first);
    first_load.reset();
    std::ofstream{scripts / "permissions.json"} << R"({"factions": ["read_factions"], "script_check:factions": ["read_factions"]})";
    auto                                      loaded = net::server_session::load_world(directory);
    constexpr std::array<std::string_view, 1> second{"/factions"};
    const auto [alice_after, bob_after] = converse(*loaded, second);
    fmt::print("Scripts: creating the world granted {}; alice heard {}; bob heard {}; after permission alice heard {}; bob heard {}\n", granted, alice_before, bob_before, alice_after, bob_after);
}

// Pipes and cables inside a hull: the building rules, the commands, removal with a part, and a
// save round trip.
auto run_connection_check(uint64_t seed) -> void {
    layout_welder layout;
    const auto    hull     = layout.hull_on_frame();
    const auto    through  = layout.snap(part_named("utility_pass_through"), hull, 2, 0);
    const auto    floor    = std::ranges::find(layout.layout.parts, hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
    const auto    on_floor = [&](std::string_view id, glm::vec3 offset) {
        const auto point = floor + offset;
        return layout.weld(place_on_surface({
                                                .part        = hull,
                                                .point       = point,
                                                .normal      = {0, 1, 0},
                                                .face_center = point
        },
                                            {.kind = part_named(id)},
                                            false));
    };
    const auto tank     = on_floor("small_tank", {-0.6f, 0, 0});
    const auto far_tank = on_floor("small_tank", {-0.6f, 0, 1.0f});
    const auto box_a    = on_floor("cable_junction_box", {-0.5f, 0, -0.9f});
    const auto box_b    = on_floor("cable_junction_box", {0.3f, 0, -0.9f});
    const auto junction = on_floor("small_pipe_junction", {0.8f, 0, 1.0f});
    on_floor("cable_junction_box", {0.25f, 0, 1.0f});
    const auto                 welded = layout.layout;
    const structure_connection pipe{
        {{{tank, 0}, {through, 2}}}},
        mismatched{{{{far_tank, 0}, {through, 0}}}}, across{{{{far_tank, 0}, {junction, 1}}}}, outside{{{{far_tank, 0}, {through, 3}}}}, cable{{{{box_a, 4}, {box_b, 5}}}};
    const auto rule = [&](const structure_layout& g, const structure_connection& c) {
        const auto problem = check_connection(g, c, world_engine_settings{}.connections_per_vessel);
        return problem == connection_problem::none ? std::string{"allowed"} : std::string{connection_problem_text(problem)};
    };
    auto piped = welded;
    piped.connections.push_back(pipe);
    const auto middle = connection_curve(piped, pipe)[8];
    const auto under  = place_on_surface({
                                             .part        = hull,
                                             .point       = glm::vec3{middle.x, floor.y, middle.z},
                                             .normal      = {0, 1, 0},
                                             .face_center = {}
    },
                                         {.kind = part_named("small_tank")},
                                         false);
    const auto weld   = [&](const structure_layout& g) {
        auto part = under;
        part.id   = g.revision + 1;
        return can_weld(g, part) ? "welds" : "is refused";
    };
    fmt::print("Connections: pipe {}, mismatched sockets: {}, pipe through the hull wall: {}, pipe across a box: {}, cable {}, pipe again: {}; a tank under the pipe {} ({} without it)\n",
               rule(welded, pipe),
               rule(welded, mismatched),
               rule(welded, outside),
               rule(welded, across),
               rule(welded, cable),
               rule(piped, pipe),
               weld(piped),
               weld(welded));

    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    scenario.vessels.push_back({.id      = 1,
                                .faction = test_faction(1),
                                .layout  = welded});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto                  player = state.register_player(test_identity(1));
    std::vector<command_status> statuses;
    uint64_t                    sequence{};
    const auto                  submit = [&](auto command) {
        command.revision = state.vessels().vessels.front().layout_revision;
        state.submit_command(player, {++sequence, command});
        gameplay_tick(state);
        for (const auto& result : state.take_command_results(player))
            statuses.push_back(result.status);
    };
    submit(connect_sockets_command{.vessel = 1, .connection = pipe});
    submit(connect_sockets_command{.vessel = 1, .connection = cable});
    submit(connect_sockets_command{.vessel = 1, .connection = pipe});
    const auto connected = *state.vessels().vessels.front().layout;
    const auto saved     = state.save_vessels();
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(saved)), {});
    const bool wz_same = serial::to_binary(restored.vessels().vessels.front().layout->connections) == serial::to_binary(connected.connections);
    submit(remove_part_command{.vessel = 1, .part = tank});
    submit(disconnect_socket_command{
        .vessel = 1,
        .socket = {box_b, 5}
    });
    submit(disconnect_socket_command{
        .vessel = 1,
        .socket = {box_b, 5}
    });
    std::string results;
    for (const auto status : statuses)
        results += fmt::format("{}{}", results.empty() ? "" : ", ", static_cast<int>(status));
    fmt::print("Connections: command results {} (applied {}, invalid {}, unknown {}); {} connected, cables {:.2f} kg, save round trip {}; {} left after removing the tank and the cable\n",
               results,
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::invalid_connection),
               static_cast<int>(command_status::unknown_connection),
               connected.connections.size(),
               cable_mass(connected),
               wz_same ? "equal" : "differs",
               state.vessels().vessels.front().layout->connections.size());

    layout_welder shafted;
    const auto    shaft_hull  = shafted.hull_on_frame();
    const auto    shaft_floor = std::ranges::find(shafted.layout.parts, shaft_hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
    const auto    gearbox_at  = [&](glm::vec3 offset) {
        const auto point = shaft_floor + offset;
        return shafted.weld(place_on_surface({
                                                 .part        = shaft_hull,
                                                 .point       = point,
                                                 .normal      = {0, 1, 0},
                                                 .face_center = point
        },
                                             {.kind = part_named("transfer_gearbox")},
                                             false));
    };
    const auto                 driving = gearbox_at({-1.0f, 0, 0}), facing = gearbox_at({1.0f, 0, 0}), offset = gearbox_at({1.0f, 0, 0.6f}), aside = gearbox_at({0.2f, 0, 1.0f}), feeding = gearbox_at({-1.0f, 0, 0.9f});
    const structure_connection straight{
        {{{driving, 1}, {facing, 2}}}},
        jointed{{{{driving, 1}, {offset, 2}}}}, steep{{{{driving, 1}, {aside, 2}}}};
    const auto shaft_group = shafted.layout;
    auto       with_shaft  = shaft_group;
    with_shaft.connections.push_back(straight);
    with_shaft.connections.push_back({{{{feeding, 1}, {offset, 2}}}});
    game_state        shaft_state(seed, false, k_debug_control_modes);
    vessel_checkpoint shaft_scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    shaft_scenario.vessels.push_back({.id      = 1,
                                      .faction = test_faction(1),
                                      .layout  = with_shaft});
    in_one_group_sim(shaft_scenario);
    add_test_players(shaft_scenario, 1);
    shaft_state.restore_world(shaft_scenario, {});
    fmt::print("Shafts: straight {} ({} points), through joints {}, too steep: {}, gearbox ends facing the same way: {}; a vessel with 2 shafts restores with {} connections\n",
               rule(shaft_group, straight),
               connection_curve(shaft_group, straight).size(),
               rule(shaft_group, jointed),
               rule(shaft_group, steep),
               rule(with_shaft, structure_connection{{{{driving, 0}, {aside, 0}}}}),
               shaft_state.vessels().vessels.front().layout->connections.size());
}

auto wind_over(uint64_t seed, glm::dvec3 position) -> glm::vec3 { return wind_at(seed, position, terrain_system::environment_at(seed, position)); }

// 300 m above the surface of the first link, in the air.
auto airship_check_location(uint64_t seed) -> std::optional<glm::dvec3> {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return std::nullopt;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    double      radius = 0;
    while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + out * radius, 12) < 0)
        radius += 25;
    return axis + out * (radius + 300);
}

// Turns a layout's up, +y, to up.
auto upright(glm::vec3 up) -> glm::quat {
    const glm::vec3 y{0, 1, 0};
    const auto      axis = glm::cross(y, up);
    return glm::normalize(glm::quat{1 + glm::dot(y, up), axis.x, axis.y, axis.z});
}

// Over-torque. A crank winds a clockwork spring through a reduction gearbox's slow side, tripling
// its push past the spring's rating, until the spring breaks. And a flywheel inside a loop of
// gearboxes whose ratios do not multiply to one, saved turning, stops within one step, wearing
// what lies between it and the jam.
auto run_shaft_wear_check() -> void {
    const auto on_floor_of = [](layout_welder& layout, structure_part_id hull) {
        const auto floor = std::ranges::find(layout.layout.parts, hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
        return [&layout, hull, floor](std::string_view id, float x, float z, float turns) {
            const auto point = floor + glm::vec3{x, 0, z};
            return layout.weld(place_on_surface({
                                                    .part        = hull,
                                                    .point       = point,
                                                    .normal      = {0, 1, 0},
                                                    .face_center = point
            },
                                                {.kind = part_named(id), .rotation = deterministic_math::angle_axis(turns * glm::half_pi<float>(), glm::vec3{0, 1, 0})},
                                                false));
        };
    };
    const auto problems_of = [](const structure_layout& layout) {
        std::vector<std::string_view> problems;
        auto                          built = layout;
        built.connections.clear();
        for (const auto& connection : layout.connections) {
            const auto found = check_connection(built, connection, world_engine_settings{}.connections_per_vessel);
            problems.push_back(found == connection_problem::none ? std::string_view{"allowed"} : connection_problem_text(found));
            built.connections.push_back(connection);
        }
        return problems;
    };

    layout_welder wound;
    const auto    wound_hull = wound.hull_on_frame();
    const auto    wound_on   = on_floor_of(wound, wound_hull);
    const auto    crank      = wound_on("hand_crank", 0, 1.2f, 0);
    const auto    gearbox    = wound_on("reduction_gearbox", 0, 0.3f, 2);
    const auto    spring     = wound_on("clockwork_spring", 0, -0.8f, 2);
    wound.layout.connections.push_back({{{{crank, 0}, {gearbox, 0}}}});
    wound.layout.connections.push_back({{{{gearbox, 1}, {spring, 0}}}});
    const auto        wound_problems = problems_of(wound.layout);
    const auto        handle         = *seat_position(*std::ranges::find(wound.layout.parts, crank, &structure_part::id), 0);
    game_state        state(0xC0FFEE1234ULL, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = wound.layout});
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = glm::dvec3{handle + glm::vec3{0, 0.5f, 0.3f}}});
    in_one_group_sim(scenario);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    state.submit_command(player, {
                                     ++sequence,
                                     take_seat_command{.character = 1, .vessel = 1, .part = crank}
    });
    gameplay_tick(state);
    state.take_command_results(player);
    const auto damage_of = [](const vessel_state& vessel, structure_part_id id) {
        const auto found = std::ranges::find(vessel.layout->parts, id, &structure_part::id);
        return found != vessel.layout->parts.end() ? found->damage : 1.0f;
    };
    float                 wind_at_first_wear{}, gearbox_damage{}, shaft_damage{};
    std::optional<double> first_wear, broken;
    for (int tick = 0; tick < 3600 && !broken; ++tick) {
        state.submit_command(player, {
                                         ++sequence,
                                         control_character_walker_command{.character = 1, .seat_inputs = {.axes = {1, 0, 0, 0}}}
        });
        const auto before = state.vessels().vessels.front();
        gameplay_tick(state);
        const auto after = state.vessels().vessels.front();
        if (!first_wear && damage_of(after, spring) > 0) {
            first_wear         = (tick + 1) / 60.0;
            wind_at_first_wear = before.shafts.winds.empty() ? 0.0f : before.shafts.winds.front().angle;
        }
        if (!std::ranges::contains(after.layout->parts, spring, &structure_part::id)) {
            broken         = (tick + 1) / 60.0;
            gearbox_damage = damage_of(before, gearbox);
            for (const auto& connection : before.layout->connections)
                shaft_damage = std::max(shaft_damage, connection.damage);
        }
    }
    const auto left = state.vessels().vessels.front();

    layout_welder jammed;
    const auto    jammed_hull = jammed.hull_on_frame();
    const auto    jammed_on   = on_floor_of(jammed, jammed_hull);
    const auto    flywheel    = jammed_on("flywheel", 0, 0.4f, 0);
    const auto    first       = jammed_on("right_angle_gearbox", 0, 1.2f, 0);
    const auto    second      = jammed_on("right_angle_gearbox", 1.0f, 1.2f, 1);
    const auto    reduction   = jammed_on("reduction_gearbox", 1.0f, 0, 0);
    const auto    third       = jammed_on("right_angle_gearbox", 1.0f, -1.2f, 2);
    const auto    fourth      = jammed_on("right_angle_gearbox", 0, -1.2f, 3);
    jammed.layout.connections.push_back({{{{flywheel, 1}, {first, 0}}}});
    jammed.layout.connections.push_back({{{{first, 1}, {second, 0}}}});
    jammed.layout.connections.push_back({{{{second, 1}, {reduction, 1}}}});
    jammed.layout.connections.push_back({{{{reduction, 0}, {third, 0}}}});
    jammed.layout.connections.push_back({{{{third, 1}, {fourth, 0}}}});
    jammed.layout.connections.push_back({{{{fourth, 1}, {flywheel, 0}}}});
    const auto  jammed_problems = problems_of(jammed.layout);
    const auto  transmissions   = shaft_transmissions(jammed.layout);
    std::string stopped         = "not built";
    if (std::ranges::all_of(jammed_problems, [](std::string_view problem) { return problem == "allowed"; })) {
        game_state        jam_state(0xC0FFEE1234ULL, false, k_debug_control_modes);
        vessel_checkpoint jam_scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 1, .next_item = 1};
        jam_scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .layout = jammed.layout, .shafts = {.speeds = {{transmissions.front().root, 8}}}});
        in_one_group_sim(jam_scenario);
        add_test_players(jam_scenario, 1);
        jam_state.restore_world(jam_scenario, {});
        gameplay_tick(jam_state);
        const auto               after = jam_state.vessels().vessels.front();
        std::vector<std::string> worn;
        for (const auto& connection : after.layout->connections)
            worn.push_back(fmt::format("{:.3f}", connection.damage));
        for (const auto id : {first, second, reduction, third, fourth})
            worn.push_back(fmt::format("{:.3f}", damage_of(after, id)));
        stopped = fmt::format("speeds left {}, shafts and gearboxes worn {}", after.shafts.speeds.size(), fmt::join(worn, ", "));
    }
    fmt::print("Shaft wear: shafts {}; the spring first wore after {:.1f} s at {:.1f} rad wound, broke after {:.1f} s, the gearbox worn {:.2f} and shafts {:.2f} then, {} parts and {} shafts left; "
               "a loop of gearboxes: shafts {}, jammed {}, a flywheel saved at 8 rad/s: {}\n",
               fmt::join(wound_problems, ", "),
               first_wear.value_or(-1),
               wind_at_first_wear,
               broken.value_or(-1),
               gearbox_damage,
               shaft_damage,
               left.layout->parts.size(),
               left.layout->connections.size(),
               fmt::join(jammed_problems, ", "),
               !transmissions.empty() && transmissions.front().wz_jammed,
               stopped);
}

// A hand crank turns a shaft propeller through the fast side of a reduction gearbox, all on a hull
// floor falling through air: holding Crank for 1 s, the propeller spins three times as fast as the
// crank and pushes the vessel along its shaft.
auto run_shaft_propeller_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto      location = *found;
    const glm::vec3 up{-glm::normalize(terrain_system::environment_at(seed, location).gravity)};
    const auto      rotation = upright(up);
    layout_welder   layout;
    const auto      hull     = layout.hull_on_frame();
    const auto      floor    = std::ranges::find(layout.layout.parts, hull, &structure_part::id)->position + glm::vec3{0, -1.17f, 0};
    const auto      on_floor = [&](std::string_view id, glm::vec3 offset, glm::quat rotation) {
        const auto point = floor + offset;
        return layout.weld(place_on_surface({
                                                .part        = hull,
                                                .point       = point,
                                                .normal      = {0, 1, 0},
                                                .face_center = point
        },
                                            {.kind = part_named(id), .rotation = rotation},
                                            false));
    };
    const auto                 crank     = on_floor("hand_crank", {0, 0, 1.4f}, {1, 0, 0, 0});
    const auto                 gearbox   = on_floor("reduction_gearbox", {0, 0, 0.4f}, {1, 0, 0, 0});
    const auto                 propeller = on_floor("shaft_propeller", {0, 0, -1.2f}, {0, 0, 1, 0});
    const structure_connection slow{
        {{{crank, 0}, {gearbox, 1}}}},
        fast{{{{gearbox, 0}, {propeller, 0}}}};
    const auto problem = [&](const structure_connection& c) {
        const auto found = check_connection(layout.layout, c, world_engine_settings{}.connections_per_vessel);
        return found == connection_problem::none ? std::string_view{"allowed"} : connection_problem_text(found);
    };
    const auto problems = fmt::format("{}, {}", problem(slow), problem(fast));
    layout.layout.connections.push_back(slow);
    layout.layout.connections.push_back(fast);
    const auto handle = *seat_position(*std::ranges::find(layout.layout.parts, crank, &structure_part::id), 0);
    struct outcome {
        command_status seated{};
        float          crank_speed{}, rotor{}, pushed{}, impulse{}, mass{};
    };
    const auto run = [&](float effort) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = location, .rotation = rotation, .layout = layout.layout});
        scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = location + glm::dvec3{rotation * (handle + glm::vec3{0, 0.5f, 0.3f})}});
        in_one_group_sim(scenario, location);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        uint64_t   sequence{};
        state.submit_command(player, {
                                         ++sequence,
                                         take_seat_command{.character = 1, .vessel = 1, .part = crank}
        });
        gameplay_tick(state);
        outcome     out{.seated = state.take_command_results(player).back().status};
        const auto  start  = state.vessels().vessels.front();
        const auto& part   = *std::ranges::find(start.layout->parts, propeller, &structure_part::id);
        const auto& module = *find_module<shaft_propeller_module>(part_definition(part.kind));
        const auto  thrust = glm::normalize(start.rotation * part.rotation * module.thrust_direction);
        for (int tick = 0; tick < 60; ++tick) {
            // Thrust follows the speed the last tick left.
            const auto before   = state.vessels().vessels.front();
            const auto speed    = rotor_speed(*before.layout, before.shafts, propeller).value_or(0);
            const auto density  = terrain_system::environment_at(seed, before.position).air_density / terrain_system::k_sea_level_air_density;
            const auto point    = before.position + glm::dvec3{before.rotation * (part.position + part.rotation * module.application_point)};
            const auto advance  = glm::dot(before.linear_velocity - wind_over(seed, point), before.rotation * part.rotation * module.thrust_direction);
            out.impulse        += propeller_load_of(module, speed, advance, static_cast<float>(density)).thrust / 60;
            state.submit_command(player, {
                                             ++sequence,
                                             control_character_walker_command{.character = 1, .seat_inputs = {.axes = {effort, 0, 0, 0}}}
            });
            gameplay_tick(state);
        }
        const auto held = state.vessels().vessels.front();
        out.crank_speed = rotor_speed(*held.layout, held.shafts, crank).value_or(0);
        out.rotor       = rotor_speed(*held.layout, held.shafts, propeller).value_or(0);
        out.pushed      = glm::dot(glm::vec3{held.linear_velocity - start.linear_velocity}, thrust);
        for (const auto& item : held.layout->parts)
            out.mass += part_mass(item);
        return out;
    };
    const auto cranked = run(1), idle = run(0);
    fmt::print("Shaft propeller: shafts {}; taking the Hand crank: result {}; holding Crank for 1 s: crank {:.2f} rad/s, propeller {:.2f} rad/s; its thrust, {:.1f} N·s in all more than without cranking, alone would speed the {:.0f} kg vessel up by {:.3f} mm/s, which gained {:.3f} mm/s along it more\n",
               problems,
               static_cast<int>(cranked.seated),
               cranked.crank_speed,
               cranked.rotor,
               cranked.impulse - idle.impulse,
               cranked.mass,
               1000 * (cranked.impulse - idle.impulse) / cranked.mass,
               1000 * (cranked.pushed - idle.pushed));
}

// The airship upright, 300 m above a link surface, with a character on the starboard propeller's
// lever. Without the operator the throttle does nothing; with it the propeller pushes forward in
// proportion to air density, and less from 20 m/s. Speeds are through the air.
auto run_airship_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto      location = *found;
    const glm::vec3 up{-glm::normalize(terrain_system::environment_at(seed, location).gravity)};
    const auto      layout         = airship_layout();
    const auto&     propeller_part = *std::ranges::find(layout.parts, part_named("propeller_engine"), &structure_part::kind);
    const auto      propeller      = propeller_part.id;
    const auto      rotation       = upright(up);
    const auto      thrust         = rotation * propeller_part.rotation * glm::normalize(find_module<thruster_module>(part_definition(propeller_part.kind))->force);
    float           mass{};
    for (const auto& part : layout.parts)
        mass += part_mass(part);
    const auto wind = wind_over(seed, location);
    const auto run  = [&](bool manned, float start_speed) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.vessels.push_back({.id              = 1,
                                    .faction         = test_faction(1),
                                    .position        = location,
                                    .rotation        = rotation,
                                    .linear_velocity = wind + thrust * start_speed,
                                    .layout          = layout,
                                    .commands        = {.throttle = 1}});
        scenario.character_walkers.push_back({.id              = 1,
                                              .faction         = test_faction(1),
                                              .player          = 1,
                                              .position        = location + glm::dvec3{rotation * glm::vec3{0, -0.25f, 2.7f}},
                                              .linear_velocity = wind + thrust * start_speed});
        in_one_group_sim(scenario, location);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        uint64_t   sequence{};
        if (manned)
            state.submit_command(player, {
                                             ++sequence,
                                             take_seat_command{.character = 1, .vessel = 1, .part = propeller}
            });
        command_status seat = command_status::applied;
        for (int tick = 0; tick < 120; ++tick) {
            gameplay_tick(state);
            for (const auto& result : state.take_command_results(player))
                if (result.status != command_status::applied)
                    seat = result.status;
        }
        const auto snapshot      = state.vessels();
        const auto restored_seat = [&] {
            game_state restored(seed, false, k_debug_control_modes);
            restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
            return restored.vessels().character_walkers.front().seat_part;
        }();
        const auto velocity = snapshot.vessels.front().linear_velocity - wind;
        return std::tuple{glm::dot(velocity, thrust) - start_speed, -glm::dot(velocity, up), snapshot.character_walkers.front().seat_part, seat, restored_seat};
    };
    const auto [idle, idle_fall, idle_seat, idle_status, idle_restored] = run(false, 0);
    const auto [speed, fall, seat, status, restored]                    = run(true, 0);
    const auto fast                                                     = std::get<0>(run(true, 20));
    fmt::print("Airship: {} parts, {:.0f} kg, air {:.3f} kg/m3; upright, after 2 s at full throttle unmanned {:.3f} m/s gained along the thrust, manned {:.3f} m/s (seat part {}, result {}, after save {}), "
               "manned from 20 m/s along the thrust {:.3f} m/s; both falling {:.2f} m/s without buoyancy\n",
               layout.parts.size(),
               mass,
               terrain_system::environment_at(seed, location).air_density,
               idle,
               speed,
               seat,
               static_cast<int>(status),
               restored,
               fast,
               fall);
}

// A loose crate of coal floating beside a spinning frame is attached to it, squared up from where it
// floats, keeping its coal; attaching it again is refused once it is gone, and so is attaching a
// vessel of several parts. Detaching the frame that holds everything is refused, detaching the crate
// takes it off with its coal at the speed the frame had there, and a one-part vessel is already
// loose. A crate spawned in the hull section takes the hull's speed there.
auto run_character_action_state_check() -> void {
    const auto& states = game_content().character_action_states;
    const auto  root   = character_walker_capabilities_of().action_state_root.index;
    const auto  leaves = [&](const std::vector<character_action_state_entry>& active) {
        return fmt::format("{}", fmt::join(character_action_state_leaves(active) | std::views::transform([&](character_action_state state) { return states[state.value].name; }), " + "));
    };
    std::vector<character_action_state_entry> active;
    std::vector<std::string>                  steps;
    const std::array                          contexts{
        character_action_context{.wz_grounded = true},
        character_action_context{.wz_grounded = true, .wz_extraction_requested = true},
        character_action_context{.wz_extraction_requested = true},
        character_action_context{.wz_grounded = true, .wz_seated = true, .wz_extraction_requested = true},
        character_action_context{.wz_grounded = true},
    };
    for (size_t tick = 1; tick <= contexts.size(); ++tick) {
        step_character_action_states(active, root, contexts[tick - 1], tick);
        steps.push_back(leaves(active));
    }
    const auto free  = std::ranges::find(active, *find_record<character_action_state_definition>("vanilla_000:60"), &character_action_state_entry::state);
    const auto fault = [&](auto change) -> std::string {
        auto changed = states;
        change(changed);
        try {
            check_character_action_state_catalog(changed);
        } catch (const game_data_error& error) {
            return fmt::format("{} at {}", error.record, error.path);
        }
        return "accepted";
    };
    const auto index = [](std::string_view id) { return find_record<character_action_state_definition>(id)->value; };
    fmt::print("Character action states: {}; free re-entered at tick {}, the root kept since tick {}; errors: {}; {}\n",
               fmt::join(steps, ", "),
               free != active.end() ? free->tick_entered : 0,
               active.front().tick_entered,
               fault([&](auto& changed) { changed[index("vanilla_000:59")].parent = catalog_reference<character_action_state_definition>{.id = "vanilla_000:67", .index = {index("vanilla_000:67")}}; }),
               fault([&](auto& changed) { changed[index("vanilla_000:61")].conditions.push_back(action_condition_seated{}); }));
}

auto run_attach_check(uint64_t seed) -> void {
    layout_welder rig;
    rig.hull_on_frame();
    rig.weld(place_on_surface({
                                  .part        = 1,
                                  .point       = {0, 0.85f, 0},
                                  .normal      = {0, 1,     0},
                                  .face_center = {0, 0.85f, 0}
    },
                              {.kind = part_named("cargo_crate")},
                              true));
    const auto        crate    = part_named("cargo_crate");
    const auto        side     = pick_structure(rig.layout, {5, 0, 0}, {-1, 0, 0}, 10);
    const auto        flush    = place_on_surface(*side, {.kind = crate}, true);
    const glm::vec3   loose_at = flush.position + glm::vec3{0.15f, 0.05f, 0};
    const auto        tilt     = glm::angleAxis(glm::radians(10.f), glm::vec3{0, 0, 1});
    const glm::dvec3  where{0, 100000, 0};
    const glm::vec3   drift{20, 0, 0}, spin{0, 0.5f, 0};
    const auto        coal = item_named("coal");
    game_state        state(seed, false, k_debug_control_modes, {}, {}, k_free_construction);
    vessel_checkpoint scenario{.next_vessel = 3, .next_player = 2, .next_character_walker = 1, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = where, .linear_velocity = drift, .angular_velocity = spin, .layout = rig.layout});
    scenario.vessels.push_back({.id               = 2,
                                .faction          = test_faction(1),
                                .position         = where + glm::dvec3{loose_at},
                                .rotation         = tilt,
                                .linear_velocity  = drift + glm::cross(spin, loose_at),
                                .angular_velocity = spin,
                                .layout           = crate_layout(),
                                .inventories      = {{.part = 1, .inventories = {{.content = {new_item_stack(coal, 3)}}}}}});
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const auto find = [&](vessel_id id) {
        const auto vessels = state.vessels().vessels;
        const auto found   = std::ranges::find(vessels, id, &vessel_state::id);
        if (found == vessels.end())
            throw std::logic_error(fmt::format("vessel {} is gone", id));
        return *found;
    };
    const auto coal_in = [&](const vessel_state& v, structure_part_id part) {
        const auto* p_held = v.inventories ? find_part_inventories(*v.inventories, part) : nullptr;
        return p_held ? inventory_item_count(p_held->inventories.front()) : 0;
    };
    // Where the client would attach the loose vessel: as it stands in the target's frame, made flush.
    const auto attaching = [&](vessel_id target, vessel_id loose) {
        const auto t = find(target), l = find(loose);
        auto       part = l.posed->parts.front();
        part.position   = glm::conjugate(t.rotation) * glm::vec3{l.position + glm::dvec3{l.rotation * part.position} - t.position};
        part.rotation   = glm::normalize(glm::conjugate(t.rotation) * l.rotation * part.rotation);
        part.id         = 0;
        const auto made = flush_against(*t.posed, part, 0.3f);
        if (!made)
            throw std::logic_error("nothing to attach against");
        return attach_part_command{.vessel = target, .revision = t.layout_revision, .loose = loose, .position = made->position, .rotation = made->rotation};
    };
    const auto world_of = [](const vessel_state& v, structure_part_id id) {
        const auto& part = *std::ranges::find(v.posed->parts, id, &structure_part::id);
        return std::pair{v.position + glm::dvec3{v.rotation * part.position}, glm::normalize(v.rotation * part.rotation)};
    };
    gameplay_tick(state);
    std::vector<int> v_results;
    const auto       floating = world_of(find(2), 1);
    const auto       attach   = attaching(1, 2);
    v_results.push_back(static_cast<int>(run(attach)));
    const auto attached_part = find(1).layout->parts.back().id;
    const auto attached_at   = world_of(find(1), attached_part);
    const auto attached_coal = coal_in(find(1), attached_part);
    v_results.push_back(static_cast<int>(run(attach_part_command{attach.vessel, find(1).layout_revision, attach.loose, attach.position, attach.rotation})));
    v_results.push_back(static_cast<int>(run(detach_part_command{1, find(1).layout_revision, 1})));
    const auto before = find(1);
    v_results.push_back(static_cast<int>(run(detach_part_command{1, before.layout_revision, attached_part})));
    const auto  after    = state.vessels();
    const auto& detached = after.vessels.back();
    const auto& carrier  = *std::ranges::find(after.vessels, vessel_id{1}, &vessel_state::id);
    const auto  expected = carrier.linear_velocity + glm::cross(carrier.angular_velocity, glm::vec3{detached.position - carrier.position});
    const auto  off      = glm::length(detached.linear_velocity - expected);
    v_results.push_back(static_cast<int>(run(attaching(detached.id, 1))));
    v_results.push_back(static_cast<int>(run(detach_part_command{detached.id, detached.layout_revision, 1})));

    const auto hull     = find(1);
    const auto hull_id  = std::ranges::find(hull.posed->parts, part_named("hull_section"), &structure_part::kind)->id;
    const auto in_hull  = world_of(hull, hull_id);
    const auto spawn_at = in_hull.first + glm::dvec3{
                                              in_hull.second * glm::vec3{-0.8f, -1.17f + 0.42f, 0}
    };
    v_results.push_back(static_cast<int>(run(spawn_vessel_command{.position = spawn_at, .rotation = in_hull.second, .part = {.kind = crate}})));
    const auto  spawned   = state.vessels();
    const auto& made      = spawned.vessels.back();
    const auto& ship      = *std::ranges::find(spawned.vessels, vessel_id{1}, &vessel_state::id);
    const auto  there     = ship.linear_velocity + glm::cross(ship.angular_velocity, glm::vec3{made.position - ship.position});
    const auto  by_origin = glm::length(spawned.groups_sim_physics.front().origin_velocity - glm::dvec3{there});
    // In the hull's frame, whose floor pulls down.
    const auto  relative  = glm::conjugate(ship.rotation) * (made.linear_velocity - there);
    fmt::print("Attach: results {} (applied {}, not loose {}, part required {}, already loose {}); the floating crate moved {:.3f} m and turned {:.1f} degrees into place, holding {} coal, "
               "detached holding {} coal at {:.4f} m/s from the frame's speed there; a crate spawned in the hull section moves {:.4f} m/s across the hull from its speed there and falls {:.3f} m/s to its floor, the group's origin {:.3f} m/s from it\n",
               fmt::join(v_results, ", "),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::not_loose),
               static_cast<int>(command_status::part_required),
               static_cast<int>(command_status::already_loose),
               glm::distance(floating.first, attached_at.first),
               glm::degrees(2 * std::acos(std::min(1.f, std::abs(glm::dot(floating.second, attached_at.second))))),
               attached_coal,
               coal_in(detached, 1),
               off,
               glm::length(glm::vec2{relative.x, relative.z}),
               -relative.y,
               by_origin);
}

// A cargo crate welded onto a frame holds items for a character beside it, refuses removal while it
// holds any and keeps them through a save; loaded with flour on the airship, it slows the airship's
// start as its mass should.
// A character with a backpack and 20 white metal shards in its pockets, 2.2 m from a cargo crate
// on a frame, crafts: a small crate before it has building tools, a tool kit by hand (into the
// backpack, too big for the pockets), then small crates with the tool kit until the shards run out
// (into the cargo crate, too big for what the backpack has left). The small crate is a part, held
// as an item. Then the first material chain: a stone shovel from what lies on the ground, which digs
// white metal gravel but not coal, shards smelted at a loose furnace 2 m away, and a crude spear.
auto run_crafting_check(uint64_t seed) -> void {
    layout_welder     rig;
    const auto        crate    = rig.weld(place_on_surface({
                                                               .part        = 1,
                                                               .point       = {0, 0.85f, 0},
                                                               .normal      = {0, 1,     0},
                                                               .face_center = {0, 0.85f, 0}
    },
                                                           {.kind = part_named("cargo_crate")},
                                                           true));
    const auto        crate_at = std::ranges::find(rig.layout.parts, crate, &structure_part::id)->position;
    const glm::dvec3  where{0, 100000, 0};
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = where, .layout = rig.layout});
    scenario.vessels.push_back({
        .id       = 3,
        .faction  = test_faction(1),
        .position = where + glm::dvec3{crate_at}
            + glm::dvec3{2.2, 0, 2},
        .layout   = {.parts = {{.id = 1, .kind = part_named("furnace")}}}
    });
    scenario.next_vessel = 4;
    scenario.character_walkers.push_back({
        .id       = 1,
        .faction  = test_faction(1),
        .player   = 1,
        .position = where + glm::dvec3{crate_at}
            + glm::dvec3{2.2, 0, 0}
    });
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const auto metal       = item_named("white_metal_shards");
    const auto small_crate = *game_content().part_items[part_named("small_crate").value];
    run(spawn_item_command{
        .destination = {{container_kind::character_walker, 1}, 0},
        .kind        = item_named("backpack")
    });
    run(spawn_item_command{
        .destination = {{container_kind::character_walker, 1}, 3},
        .kind        = metal,
        .count       = 20
    });
    const auto       craft = [&](std::string_view recipe) { return static_cast<int>(run(craft_recipe_command{.character = 1, .recipe = vanilla_named<recipe_definition>(recipe)})); };
    std::vector<int> v_results{craft("small_crate"), craft("tool_kit")};
    for (int i = 0; i < 3; ++i)
        v_results.push_back(craft("small_crate"));
    const auto count = [](this const auto& self, const std::vector<inventory_instance>& inventories, item_kind kind) -> uint64_t {
        uint64_t total{};
        for (const auto& inventory : inventories)
            for (const auto& stack : inventory.content)
                total += (stack.kind == kind ? stack.count : 0) + self(stack.inventories, kind);
        return total;
    };
    const auto in_crate = [&](const game_state& from) {
        const auto  vessels = from.vessels().vessels;
        const auto* p_held  = vessels.front().inventories ? find_part_inventories(*vessels.front().inventories, crate) : nullptr;
        return p_held ? count(p_held->inventories, small_crate) : 0;
    };
    const auto& carried       = *state.vessels().character_walkers.front().inventories;
    const auto  backpack_kits = carried[0].content.empty() ? 0 : count(carried[0].content.front().inventories, item_named("tool_kit"));
    const auto  metal_left    = count(carried, metal);

    const inventory_address backpack{
        {container_kind::item, carried[0].content.front().id},
        0
    };
    for (const auto& [name, number] : {
             std::pair{"stone",           1},
             {"plant_fiber",     3},
             {"wood_stick",      2},
             {"white_metal_ore", 8},
             {"coal",            4}
    })
        run(spawn_item_command{.destination = backpack, .kind = item_named(name), .count = static_cast<uint32_t>(number)});
    std::vector<int> v_chain{craft("stone_shovel"), craft("stone_pickaxe"), craft("white_metal_shards"), craft("white_metal_shards"), craft("white_metal_shards"), craft("crude_white_metal_spear")};
    const auto       extractor_name = [&](std::string_view resource) {
        const auto  walker      = state.vessels().character_walkers.front();
        const auto* p_extractor = held_extractor(*walker.inventories, walker.id, walker.held_main_hand, vanilla_named<deposit_resource_definition>(resource));
        if (!p_extractor)
            return std::string{"none"};
        if (p_extractor == &character_walker_capabilities_of().bare_hands)
            return std::string{"bare hands"};
        for (const auto& definition : game_content().items)
            if (find_module<hand_extractor_module>(definition) == p_extractor)
                return definition.name;
        return std::string{"?"};
    };
    std::string extractors  = fmt::format("empty hands: white metal gravel {}, coal {}, loose stones {}", extractor_name("white_metal_ore"), extractor_name("coal"), extractor_name("loose_stone"));
    extractors             += fmt::format("; holding the stone shovel from the backpack {}", static_cast<int>(run(hold_item_command{
                                                                                                 .character = 1,
                                                                                                 .hand      = hand_side::main,
                                                                                                 .item      = held_item{backpack, item_named("stone_shovel")}
    })));
    const auto& chained     = *state.vessels().character_walkers.front().inventories;
    game_state  restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto& crated = item_definition_of(small_crate);
    fmt::print("Crafting: results {} (applied {}, missing materials {}, no crafting environment {}); tool kits in the backpack {}, small crates in the cargo crate {} ({:.1f} kg and {:.1f} L each), white metal left {}; {} after a save; a straight corridor is an item {}\n",
               v_results,
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::missing_materials),
               static_cast<int>(command_status::no_crafting_environment),
               backpack_kits,
               in_crate(state),
               crated.mass,
               crated.volume_full * 1000,
               metal_left,
               in_crate(restored),
               game_content().part_items[part_named("straight_corridor").value].has_value());
    fmt::print("Material chain: results {}; extractors: {}; stone shovels {}, shards left {}, crude spears {}, ore left {}, coal left {}\n",
               v_chain,
               extractors,
               count(chained, item_named("stone_shovel")),
               count(chained, metal),
               count(chained, item_named("crude_white_metal_spear")),
               count(chained, item_named("white_metal_ore")),
               count(chained, item_named("coal")));
}

// Building from materials (docs/construction.md#building-from-materials), without free construction,
// by a character in space: a small crate is refused 30 m away and with nothing to pay, placed from
// one stored in the backpack with the 2 coal it holds, then built from 6 shards; a 3 m corridor takes its recipe's count for
// 1 m grown by mass, and one shard fewer is refused; a crate welded onto the first takes 6 shards,
// and a second weld with none is refused. Crafting the corridor's recipe is refused.
// Holding (docs/inventory.md#holding): a belt with two holsters and a pouch, a backpack with its
// holster and the pockets; the grip rules, what extraction works with, letting go of what leaves its
// quick inventory, a save round trip and carrying a basket.
auto run_holding_check(uint64_t seed) -> void {
    const glm::dvec3  where{0, 100000, 0};
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = where});
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return static_cast<int>(results.empty() ? command_status::count : results.back().status);
    };
    const auto walker = [&] { return state.vessels().character_walkers.front(); };
    const auto own    = [](uint8_t index) { return inventory_address{
                                                {container_kind::character_walker, 1},
                                                index
 }; };
    const auto inside = [](item_id id, uint8_t index) { return inventory_address{
                                                            {container_kind::item, id},
                                                            index
 }; };
    const auto spawn  = [&](inventory_address destination, std::string_view name) { return run(spawn_item_command{.destination = destination, .kind = item_named(name)}); };
    // Container items take IDs in spawn order.
    spawn(own(2), "belt");
    spawn(inside(1, 0), "belt_holster");
    spawn(inside(1, 1), "belt_holster");
    spawn(inside(1, 2), "pouch");
    spawn(own(0), "backpack");
    const auto spear_in_belt_holster = spawn(inside(2, 0), "stone_spear");
    const auto pickaxe_in_pockets    = spawn(own(3), "stone_pickaxe");
    spawn(inside(2, 0), "stone_pickaxe");
    spawn(inside(3, 0), "stone_axe");
    spawn(inside(4, 0), "ration_pack");
    spawn(own(3), "hand_extractor");
    spawn(inside(5, 1), "stone_shovel");
    spawn(inside(5, 0), "stone_spear");
    std::vector<std::string_view> quick_names;
    {
        const auto shown = walker();
        for (const auto& quick : quick_items(inventory_definitions_of(container_kind::character_walker), *shown.inventories, {container_kind::character_walker, 1}))
            quick_names.push_back(item_definition_of(quick.p_stack->kind).name);
    }
    const auto item  = [&](inventory_address address, std::string_view name) { return held_item{address, item_named(name)}; };
    const auto hold  = [&](hand_side hand, std::optional<held_item> held) { return run(hold_item_command{.character = 1, .hand = hand, .item = held}); };
    const auto hands = [&] {
        const auto shown   = walker();
        const auto name_of = [&](const std::optional<held_item>& held) -> std::string_view {
            const auto* p_stack = held_stack(*shown.inventories, shown.id, held);
            return p_stack ? std::string_view{item_definition_of(p_stack->kind).name} : std::string_view{"-"};
        };
        return fmt::format("{}/{}", name_of(shown.held_main_hand), name_of(shown.held_off_hand));
    };
    const auto extractor_for = [&](std::string_view resource) -> std::string {
        const auto  shown       = walker();
        const auto* p_extractor = held_extractor(*shown.inventories, shown.id, shown.held_main_hand, vanilla_named<deposit_resource_definition>(resource));
        if (!p_extractor)
            return "none";
        if (p_extractor == &character_walker_capabilities_of().bare_hands)
            return "bare hands";
        for (const auto& definition : game_content().items)
            if (find_module<hand_extractor_module>(definition) == p_extractor)
                return definition.name;
        return "?";
    };
    std::vector<int>         v_statuses;
    std::vector<std::string> v_hands;
    const auto               step = [&](hand_side hand, std::optional<held_item> held) {
        v_statuses.push_back(hold(hand, held));
        v_hands.push_back(hands());
    };
    step(hand_side::main, item(inside(2, 0), "stone_pickaxe"));
    step(hand_side::off, item(inside(3, 0), "stone_axe"));
    step(hand_side::main, item(inside(5, 1), "stone_shovel"));
    step(hand_side::off, item(inside(3, 0), "stone_axe"));
    step(hand_side::main, item(inside(5, 0), "stone_spear"));
    step(hand_side::off, item(inside(5, 1), "stone_shovel"));
    step(hand_side::main, item(own(3), "hand_extractor"));
    std::string extraction = fmt::format("hand extractor: coal {}, loose stones {}", extractor_for("coal"), extractor_for("loose_stone"));
    hold(hand_side::main, std::nullopt);
    extraction += fmt::format("; empty main hand: coal {}, loose stones {}", extractor_for("coal"), extractor_for("loose_stone"));
    hold(hand_side::main, item(inside(2, 0), "stone_pickaxe"));
    extraction += fmt::format("; stone pickaxe: coal {}", extractor_for("coal"));
    run(move_item_command{.character = 1, .source = inside(2, 0), .stack = 0, .kind = item_named("stone_pickaxe"), .count = 1, .destination = inside(5, 0)});
    const auto after_stowing = hands();
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto restored_off = restored.vessels().character_walkers.front().held_off_hand == walker().held_off_hand;
    spawn(own(4), "basket");
    const auto carrying      = hands();
    const auto hold_carrying = hold(hand_side::main, item(inside(3, 0), "stone_axe"));
    const auto bare_carrying = extractor_for("loose_stone");
    run(drop_item_command{.character = 1, .source = own(4), .stack = 0, .kind = item_named("basket"), .count = 1});
    const auto hold_dropped = hold(hand_side::main, item(inside(3, 0), "stone_axe"));
    fmt::print("Holding: refused a spear in a belt holster {} and a stone pickaxe in the pockets {}; quick items {}; holds {} giving main/off {}\n", spear_in_belt_holster, pickaxe_in_pockets, quick_names, v_statuses, v_hands);
    fmt::print("Holding: {}; stowed in the backpack {}; off hand after a save {}; carrying a basket {}, holding then {}, bare hands then {}; after dropping it holding {} gives {}\n",
               extraction,
               after_stowing,
               restored_off ? "equal" : "differs",
               carrying,
               hold_carrying,
               bare_carrying,
               hold_dropped,
               hands());

    // Set down, then thrown as hard as allowed: after a second the thrown basket is farther off.
    const auto basket_distances = [&] {
        std::vector<double> distances;
        const auto          now = state.vessels();
        for (const auto& vessel : now.vessels)
            if (vessel.posed->parts.front().kind == part_named("basket"))
                distances.push_back(glm::distance(vessel.position, now.character_walkers.front().position));
        return distances;
    };
    spawn(own(4), "basket");
    run(drop_item_command{.character = 1, .source = own(4), .stack = 0, .kind = item_named("basket"), .count = 1, .speed = k_throw_speed_limit});
    for (int tick = 0; tick < 60; ++tick)
        gameplay_tick(state);
    const auto distances = basket_distances();
    spawn(own(4), "basket");
    const auto too_fast = state.submit_command(player, {
                                                           sequence + 1,
                                                           drop_item_command{.character = 1, .source = own(4), .stack = 0, .kind = item_named("basket"), .count = 1, .speed = k_throw_speed_limit * 1.5f}
    })
                              .status;
    fmt::print("Throwing: faster than {} m/s refused {}; after a second the basket set down is {:.1f} m away and the thrown one {:.1f} m\n", k_throw_speed_limit, too_fast == command_status::invalid_payload ? "yes" : "no", distances.size() == 2 ? distances[0] : -1.0, distances.size() == 2 ? distances[1] : -1.0);
}

auto run_construction_check(uint64_t seed) -> void {
    const glm::dvec3  where{0, 100000, 0};
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = where});
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_result{.status = command_status::count} : results.back();
    };
    const auto crate  = part_named("small_crate");
    const auto shards = item_named("white_metal_shards");
    run(spawn_item_command{
        .destination = {{container_kind::character_walker, 1}, 0},
        .kind        = item_named("backpack")
    });
    const inventory_address backpack{
        {container_kind::item, state.vessels().character_walkers.front().inventories->front().content.front().id},
        0
    };
    const auto       give_into = [&](inventory_address destination, item_kind kind, uint32_t count) { run(spawn_item_command{.destination = destination, .kind = kind, .count = count}); };
    const auto       give      = [&](item_kind kind, uint32_t count) { give_into(backpack, kind, count); };
    const auto       held      = [&](item_kind kind) { return inventory_loose_count(*state.vessels().character_walkers.front().inventories, kind); };
    const auto       place     = [&](part_kind kind, glm::dvec3 offset, std::vector<float> parameters = {}) { return run(spawn_vessel_command{
                                                                                                                  .position = where + offset,
                                                                                                                  .part     = {.kind = kind, .parameters = std::move(parameters)}
 }); };
    std::vector<int> v_results;
    v_results.push_back(static_cast<int>(place(crate, {30, 0, 0}).status));
    v_results.push_back(static_cast<int>(place(crate, {2, 0, 0}).status));
    give(*game_content().part_items[crate.value], 1);
    const auto in_backpack = state.vessels().character_walkers.front().inventories->front().content.front().inventories.front().content;
    give_into({
                  {container_kind::item, in_backpack.front().id},
                  0
    },
              item_named("coal"),
              2);
    const auto stored = place(crate, {2, 0, 0});
    uint64_t   coal_in_placed{};
    for (const auto& vessel : state.vessels().vessels)
        if (vessel.id == stored.vessel && vessel.inventories && !vessel.inventories->empty())
            coal_in_placed = inventory_loose_count(vessel.inventories->front().inventories, item_named("coal"));
    v_results.push_back(static_cast<int>(stored.status));
    const auto stored_left = inventory_holds_kind(*state.vessels().character_walkers.front().inventories, *game_content().part_items[crate.value]) ? 1 : 0;
    give(shards, 6);
    v_results.push_back(static_cast<int>(place(crate, {-2, 0, 0}).status));
    const auto           shards_after_crate = held(shards);
    const auto           corridor           = part_named("straight_corridor");
    const structure_part three_metres{.kind = corridor, .parameters = {3}};
    const auto           needed = construction_count(recipe_definition_of(vanilla_named<recipe_definition>("straight_corridor")).inputs.front().count, construction_scale(three_metres));
    give(shards, needed - 1);
    v_results.push_back(static_cast<int>(place(corridor, {0, 0, -6}, {3}).status));
    give(shards, 1);
    v_results.push_back(static_cast<int>(place(corridor, {0, 0, -6}, {3}).status));
    const auto shards_after_corridor = held(shards);
    give(shards, 6);
    const auto onto_face = [&](glm::vec3 normal) {
        const auto vessels = state.vessels().vessels;
        const auto first   = std::ranges::find(vessels, stored.vessel, &vessel_state::id);
        const auto at      = std::ranges::find(first->posed->parts, structure_part_id{1}, &structure_part::id)->position + normal * 0.16f;
        return weld_part_command{stored.vessel, first->layout_revision, place_on_surface({.part = 1, .point = at, .normal = normal, .face_center = at}, {.kind = crate}, true)};
    };
    v_results.push_back(static_cast<int>(run(onto_face({0, 1, 0})).status));
    v_results.push_back(static_cast<int>(run(onto_face({1, 0, 0})).status));
    v_results.push_back(static_cast<int>(run(craft_recipe_command{.character = 1, .recipe = vanilla_named<recipe_definition>("straight_corridor")}).status));
    const auto final_vessels  = state.vessels().vessels;
    const auto parts_in_first = std::ranges::find(final_vessels, stored.vessel, &vessel_state::id)->layout->parts.size();
    fmt::print("Construction: results {} (applied {}, no builder in reach {}, missing materials {}, built in place only {}); stored crates left {}, coal it held now in the placed crate {}, shards left {} after the crate recipe and {} after a 3 m corridor of {} shards ({} for 1 m), {} parts in the welded crate stack, {} shards left\n",
               v_results,
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::no_builder_in_reach),
               static_cast<int>(command_status::missing_materials),
               static_cast<int>(command_status::built_in_place_only),
               stored_left,
               coal_in_placed,
               shards_after_crate,
               shards_after_corridor,
               needed,
               recipe_definition_of(vanilla_named<recipe_definition>("straight_corridor")).inputs.front().count,
               parts_in_first,
               held(shards));
}

// Mixtures (docs/mixtures.md): what smelting takes and leaves for ores of several grades, the alloys
// along the share of red metal, and a character beside a furnace, holding two batches of rich ore,
// that smelts them, forges a pickaxe and builds a small pipe junction, whose materials survive a save and
// picking it up and dropping it again.
auto run_mixture_check(uint64_t seed) -> void {
    const auto white = vanilla_named<mixture_component_definition>("white_metal"), red = vanilla_named<mixture_component_definition>("red_metal"), stone = vanilla_named<mixture_component_definition>("stone");
    const auto ore = item_named("white_metal_ore"), coal = item_named("coal"), shards = item_named("white_metal_shards");
    const auto graded = [&](uint32_t count, double of_white, double of_red) {
        auto stack                        = new_item_stack(ore, count);
        stack.traits.material.composition = composition_of(
            mixture_masses{
                {white, of_white             },
                {red,   of_red               },
                {stone, 1 - of_white - of_red}
        },
            1);
        return stack;
    };
    std::vector<std::string> v_smelts;
    for (const auto& [of_white, of_red] : {
             std::pair{0.25, 0.0 },
             std::pair{0.25, 0.1 },
             std::pair{0.4,  0.05},
             std::pair{0.45, 0.0 },
             std::pair{0.6,  0.1 }
    }) {
        const auto&                     recipe = recipe_definition_of(vanilla_named<recipe_definition>("white_metal_shards"));
        std::vector<inventory_instance> held{{.content = {graded(20, of_white, of_red), new_item_stack(coal, 20)}}};
        std::vector<item_stack>         taken;
        double                          in{}, out{};
        for (const auto& input : recipe.inputs) {
            auto need = recipe_need_of(input);
            take_recipe_input(held, input, need, taken);
        }
        std::string made;
        for (const auto& stack : taken)
            in += item_mass(stack);
        for (const auto& stack : recipe_makes(recipe, taken)) {
            out  += item_mass(stack);
            made += fmt::format(", {} {}", stack.count, item_definition_of(stack.kind).name);
            if (stack.kind == shards)
                made += fmt::format(" ({})", alloy_name(alloy_of(item_composition(stack))->alloy));
        }
        v_smelts.push_back(fmt::format("{:.0f}%+{:.0f}%: {} ore {} coal{}{}", of_white * 100, of_red * 100, taken[0].count, taken[1].count, made, out <= in ? "" : " MASS GAINED"));
    }
    std::vector<std::string> v_alloys;
    for (const int share : {0, 4, 5, 10, 14, 18, 29, 31}) {
        const auto found = *alloy_of(composition_of(
            mixture_masses{
                {white, 100 - share},
                {red,   share      }
        },
            1));
        v_alloys.push_back(fmt::format("{}% {} {:.2f}/{:.2f}", share, alloy_name(found.alloy), found.properties.hardness, found.properties.toughness));
    }
    fmt::print("Smelting by grade: {}; hardness/toughness by red metal: {}\n", fmt::join(v_smelts, "; "), fmt::join(v_alloys, ", "));

    const glm::dvec3  where{0, 100000, 0};
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 2};
    scenario.vessels.push_back({
        .id       = 1,
        .faction  = test_faction(1),
        .position = where + glm::dvec3{0, 0, 2},
        .layout   = {.parts = {{.id = 1, .kind = part_named("furnace")}}}
    });
    auto inventories                = std::vector<inventory_instance>(inventory_definitions_of(container_kind::character_walker).size());
    auto backpack                   = new_item_stack(item_named("backpack"), 1, 1);
    backpack.inventories[0].content = {graded(5, 0.4, 0.05), graded(10, 0.6, 0.05), new_item_stack(coal, 20), new_item_stack(item_named("tool_kit"), 1), new_item_stack(item_named("plant_fiber"), 1), new_item_stack(item_named("wood_stick"), 1)};
    inventories[0].content.push_back(std::move(backpack));
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = where, .inventories = std::move(inventories)});
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_result{.status = command_status::count} : results.back();
    };
    const auto craft = [&](std::string_view recipe) { return static_cast<int>(run(craft_recipe_command{.character = 1, .recipe = vanilla_named<recipe_definition>(recipe)}).status); };
    const auto in    = [](const game_state& from, item_kind kind) {
        std::vector<std::string> v_found;
        const auto               visit = [&](this const auto& self, const std::vector<inventory_instance>& held) -> void {
            for (const auto& inventory : held)
                for (const auto& stack : inventory.content) {
                    if (const auto& [power, durability, lightness] = stack.traits.material.qualities; stack.kind == kind)
                        v_found.push_back(fmt::format("{} of {} {}/{}/{} {:.2f} kg", stack.count, composition_text(item_composition(stack)), power, durability, lightness, item_mass(stack)));
                    self(stack.inventories);
                }
        };
        visit(*from.vessels().character_walkers.front().inventories);
        return fmt::format("{}", fmt::join(v_found, " and "));
    };
    std::vector<int> v_results{craft("white_metal_shards"), craft("white_metal_shards"), craft("white_metal_shards")};
    const auto       smelted = in(state, shards);
    v_results.push_back(craft("crude_white_metal_pickaxe"));
    const auto placed = run(spawn_vessel_command{
        .position = where + glm::dvec3{2, 0, 0},
        .part     = {.kind = part_named("small_pipe_junction")}
    });
    v_results.push_back(static_cast<int>(placed.status));
    const auto part_in = [&](const game_state& from) {
        const auto vessels = from.vessels().vessels;
        const auto found   = std::ranges::find_if(vessels, [](const vessel_state& vessel) { return vessel.layout->parts.front().kind == part_named("small_pipe_junction"); });
        if (found == vessels.end())
            return std::string{"nothing"};
        const auto& part                           = found->layout->parts.front();
        const auto& [power, durability, lightness] = part.material.qualities;
        return fmt::format("{} {}/{}/{} {:.2f} kg", composition_text(part.material.composition), power, durability, lightness, part_mass(part));
    };
    const auto built = part_in(state);
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto pickaxe       = item_named("crude_white_metal_pickaxe");
    const bool wz_same       = part_in(restored) == built && in(restored, pickaxe) == in(state, pickaxe);
    const auto junction_item = *game_content().part_items[part_named("small_pipe_junction").value];
    v_results.push_back(static_cast<int>(run(pick_up_command{.character = 1, .vessel = placed.vessel}).status));
    const auto              picked_up = in(state, junction_item);
    const auto              pockets   = *state.vessels().character_walkers.front().inventories;
    const auto&             stored    = pockets[0].content.front().inventories.front().content;
    const inventory_address in_backpack{
        {container_kind::item, 1},
        0
    };
    const auto at = std::ranges::find(stored, junction_item, &item_stack::kind);
    if (at != stored.end())
        v_results.push_back(static_cast<int>(run(drop_item_command{.character = 1, .source = in_backpack, .stack = static_cast<uint32_t>(at - stored.begin()), .kind = junction_item, .count = 1}).status));
    fmt::print("Materials: results {}; shards {}; pickaxe {}; rocky slag {}, metal slag {}; small pipe junction built of {}, {} after a save, picked up as {}, {} once dropped\n",
               v_results,
               smelted,
               in(state, pickaxe),
               in(state, item_named("rocky_slag")),
               in(state, item_named("metal_slag")),
               built,
               wz_same ? "the same" : "DIFFERENT",
               picked_up,
               part_in(state) == built ? "the same" : "DIFFERENT");
}

// Frames flung at others: at 21 m/s against a lone frame, which dents both; at 30 m/s through the
// hull section between a frame and another hull section, which destroys both, the far hull section
// coming loose as its own vessel; and at 30 m/s through a small crate holding coal, which spills.
// Then a character with a stone hammer repairs a frame saved half destroyed.
auto run_damage_check(uint64_t seed) -> void {
    const glm::dvec3 where{0, 100000, 0};
    layout_welder    chain;
    const auto       hull = chain.hull_on_frame();
    chain.snap(part_named("hull_section"), hull, 0, 0);
    const auto        hull_at = glm::dvec3{std::ranges::find(chain.layout.parts, hull, &structure_part::id)->position};
    const auto        coal    = item_named("coal");
    vessel_checkpoint scenario{.next_vessel = 8, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    const auto        add = [&](vessel_id id, glm::dvec3 position, glm::vec3 velocity, structure_layout layout, vessel_contents_list inventories = {}) {
        scenario.vessels.push_back({.id = id, .position = where + position, .linear_velocity = velocity, .layout = std::move(layout), .inventories = std::move(inventories)});
    };
    add(1, {}, {}, frame_layout());
    add(2, {-6, 0, 0}, {21, 0, 0}, frame_layout());
    add(3, {0, 0, 40}, {}, chain.layout);
    add(4, glm::dvec3{0, 0, 40} + hull_at + glm::dvec3{9, 0, 0}, {-30, 0, 0}, frame_layout());
    add(5, {
               0,
               0,
               80
    },
        {},
        {.parts = {{.id = 1, .kind = part_named("small_crate")}}},
        {{.part = 1, .inventories = {{.content = {new_item_stack(coal, 5)}}}}});
    add(6, {-6, 0, 80}, {30, 0, 0}, frame_layout());
    auto half_destroyed                 = frame_layout();
    half_destroyed.parts.front().damage = 0.5f;
    add(7, {0, 0, 120}, {}, half_destroyed);
    scenario.character_walkers.push_back({
        .id       = 1,
        .faction  = test_faction(1),
        .player   = 1,
        .position = where + glm::dvec3{0, 2, 120}
    });
    add_test_players(scenario, 1);
    in_one_group_sim(scenario, where);
    game_state state(seed, false, k_debug_control_modes);
    state.restore_world(scenario, {});
    for (int i = 0; i < 120; ++i)
        gameplay_tick(state);
    const auto       player = state.register_player(test_identity(1));
    uint64_t         sequence{};
    std::vector<int> v_results;
    const auto       run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        v_results.push_back(static_cast<int>(results.empty() ? command_status::count : results.back().status));
    };
    const auto              hammer = item_named("stone_hammer");
    const inventory_address pockets{
        {container_kind::character_walker, 1},
        3
    };
    run(spawn_item_command{.destination = pockets, .kind = hammer});
    run(hold_item_command{
        .character = 1,
        .hand      = hand_side::main,
        .item      = held_item{pockets, hammer}
    });
    run(gather_command{
        .character = 1,
        .target    = repaired_part{7, 1}
    });
    const auto repaired_after = [&](int seconds) {
        for (int i = 0; i < seconds * 60; ++i)
            gameplay_tick(state);
        const auto now = state.vessels().vessels;
        return std::ranges::find(now, vessel_id{7}, &vessel_state::id)->layout->parts.front().damage;
    };
    const auto  after_five = repaired_after(5);
    const auto  after_ten  = repaired_after(6);
    const auto  still      = state.vessels().character_walkers.front().extract.has_value();
    const auto  vessels    = state.vessels().vessels;
    const auto  find       = [&](vessel_id id) { return std::ranges::find(vessels, id, &vessel_state::id); };
    const auto  damage     = [&](vessel_id id) { return find(id) == vessels.end() ? -1.0f : find(id)->layout->parts.front().damage; };
    std::string loose_hulls;
    uint64_t    spilled{};
    size_t      piles{};
    for (const auto& vessel : vessels) {
        if (vessel.id >= 7 && vessel.layout->parts.size() == 1 && vessel.layout->parts.front().kind == part_named("hull_section"))
            loose_hulls += fmt::format("{}vessel {} at {:.1f} m/s", loose_hulls.empty() ? "" : ", ", vessel.id, glm::length(vessel.linear_velocity));
        if (vessel.layout->parts.front().kind == game_content().loose_items && vessel.inventories) {
            ++piles;
            spilled += inventory_loose_count(vessel.inventories->front().inventories, coal);
        }
    }
    fmt::print("Damage: frames meeting at 21 m/s left with damage {:.2f} and {:.2f}; at 30 m/s the struck chain has {} parts{}, the frame {}, loose hull sections: {}; the struck crate {}, {} of 5 coal spilled in {} piles; repairing with a stone hammer (results {}), the half destroyed frame has damage {:.2f} after 5 s and {:.2f} after 11 s, still repairing {}\n",
               damage(1),
               damage(2),
               find(3) == vessels.end() ? 0 : find(3)->layout->parts.size(),
               find(3) == vessels.end() ? "" : fmt::format(" (hull section {})", std::ranges::any_of(find(3)->layout->parts, [&](const auto& part) { return part.id == hull; }) ? "kept" : "gone"),
               find(4) == vessels.end() ? "destroyed" : fmt::format("left with damage {:.2f}", damage(4)),
               loose_hulls.empty() ? std::string{"none"} : loose_hulls,
               find(5) == vessels.end() ? "destroyed" : fmt::format("left with damage {:.2f}", damage(5)),
               spilled,
               piles,
               v_results,
               after_five,
               after_ten,
               still);
}

auto run_storage_check(uint64_t seed) -> void {
    layout_welder     rig;
    const auto        crate    = rig.weld(place_on_surface({
                                                               .part        = 1,
                                                               .point       = {0, 0.85f, 0},
                                                               .normal      = {0, 1,     0},
                                                               .face_center = {0, 0.85f, 0}
    },
                                                           {.kind = part_named("cargo_crate")},
                                                           true));
    const auto        crate_at = std::ranges::find(rig.layout.parts, crate, &structure_part::id)->position;
    const glm::dvec3  where{0, 100000, 0};
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = where, .layout = rig.layout});
    scenario.character_walkers.push_back({
        .id       = 1,
        .faction  = test_faction(1),
        .player   = 1,
        .position = where + glm::dvec3{crate_at}
            + glm::dvec3{2.2, 0, 0}
    });
    in_one_group_sim(scenario, where);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const inventory_address hold{
        {container_kind::vessel_part, 1, crate},
        0
    };
    const inventory_address pockets{
        {container_kind::character_walker, 1},
        3
    };
    const auto coal = item_named("coal");
    const auto held = [&](const game_state& from) {
        const auto  vessels = from.vessels().vessels;
        const auto* p_held  = vessels.front().inventories ? find_part_inventories(*vessels.front().inventories, crate) : nullptr;
        return p_held ? inventory_item_count(p_held->inventories.front()) : 0;
    };
    std::vector<int> v_results;
    v_results.push_back(static_cast<int>(run(spawn_item_command{.destination = hold, .kind = coal, .count = 3})));
    v_results.push_back(static_cast<int>(run(move_item_command{.character = 1, .source = hold, .stack = 0, .kind = coal, .count = 1, .destination = pockets})));
    v_results.push_back(static_cast<int>(run(remove_part_command{1, state.vessels().vessels.front().layout_revision, crate})));
    const auto in_crate = held(state);
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto after_save = held(restored);
    v_results.push_back(static_cast<int>(run(move_item_command{.character = 1, .source = hold, .stack = 0, .kind = coal, .count = 2, .destination = pockets})));
    const bool wz_emptied = !state.vessels().vessels.front().inventories || state.vessels().vessels.front().inventories->empty();
    v_results.push_back(static_cast<int>(run(remove_part_command{1, state.vessels().vessels.front().layout_revision, crate})));

    // Under the same thrust in space, the speed gained beyond coasting goes as one over the mass.
    layout_welder rocket;
    const auto    stored = rocket.weld(place_on_surface({
                                                            .part        = 1,
                                                            .point       = {0, 0.85f, 0},
                                                            .normal      = {0, 1,     0},
                                                            .face_center = {0, 0.85f, 0}
    },
                                                        {.kind = part_named("cargo_crate")},
                                                        true));
    rocket.weld(place_on_surface({
                                     .part        = 1,
                                     .point       = {0, 0, 1},
                                     .normal      = {0, 0, 1},
                                     .face_center = {0, 0, 1}
    },
                                 {.kind = part_named("main_engine")},
                                 true));
    float mass{};
    for (const auto& part : rocket.layout.parts)
        mass += part_mass(part);
    constexpr uint32_t sacks         = 10;
    const auto         flour         = item_named("flour_sack");
    const auto         velocity_with = [&](uint32_t load, float throttle) {
        game_state        flying(seed, false, k_debug_control_modes);
        vessel_checkpoint setup{.next_vessel = 2, .next_player = 2, .next_character_walker = 1, .next_item = 1};
        setup.vessels.push_back({.id = 1, .faction = test_faction(1), .position = where, .layout = rocket.layout, .commands = {.throttle = throttle}});
        in_one_group_sim(setup, where);
        add_test_players(setup, 1);
        flying.restore_world(setup, {});
        const auto pilot = flying.register_player(test_identity(1));
        uint64_t   order{};
        if (load)
            flying.submit_command(pilot, {
                                             ++order,
                                             spawn_item_command{.destination = {{container_kind::vessel_part, 1, stored}, 0}, .kind = flour, .count = load}
            });
        for (int tick = 0; tick < 60; ++tick)
            gameplay_tick(flying);
        return glm::dvec3{flying.vessels().vessels.front().linear_velocity};
    };
    const auto coasting = velocity_with(0, 0);
    const auto empty    = glm::length(velocity_with(0, 1) - coasting);
    const auto loaded   = glm::length(velocity_with(sacks, 1) - coasting);
    const auto added    = sacks * item_definition_of(flour).mass;
    fmt::print("Storage: crate results {} (applied {}, storage not empty {}); {} coal left in the crate, {} after a save, emptied {}; a {:.0f} kg rocket with {:.0f} kg of flour in its crate gained {:.3f} m/s "
               "against {:.3f} m/s empty, {:.4f} of it where {:.4f} is expected\n",
               fmt::join(v_results, ", "),
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::storage_not_empty),
               in_crate,
               after_save,
               wz_emptied,
               mass,
               added,
               loaded,
               empty,
               loaded / empty,
               mass / (mass + added));
}

// The upright airship, without propellers working, from the gas temperature at which its envelope
// carries its weight: for 10 s with the burner off, and with a character on the burner at full
// buoyancy; then from the air's temperature with the burner on, which falls far enough to land.
auto run_buoyancy_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto  air      = terrain_system::environment_at(seed, *found);
    const auto  up       = glm::vec3{-glm::normalize(air.gravity)};
    const auto  rotation = upright(up);
    const auto  layout   = airship_layout();
    const auto& envelope = *std::ranges::find(layout.parts, part_named("gas_envelope"), &structure_part::kind);
    const auto& burner   = *std::ranges::find(layout.parts, part_named("burner"), &structure_part::kind);
    const auto* p_gas    = find_module<lifting_gas_envelope_module>(part_definition(envelope.kind));
    const auto  volume   = part_geometry_of(envelope)->volume;
    float       mass{};
    for (const auto& part : layout.parts)
        mass += part_mass(part);
    const auto hover = air.pressure * p_gas->gas_molar_mass / (8.314462618 * (air.air_density - mass / (p_gas->lift_multiplier * volume)));
    const auto run   = [&](float temperature, bool wz_burning) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = *found, .rotation = rotation, .layout = layout, .commands = {.buoyancy = 1}, .gas_temperature = temperature});
        if (wz_burning)
            scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = *found + glm::dvec3{rotation * (*seat_position(burner, 0) + glm::vec3{0, -0.3f, 0})}});
        in_one_group_sim(scenario, *found);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        if (wz_burning)
            state.submit_command(player, {
                                             1,
                                             take_seat_command{.character = 1, .vessel = 1, .part = burner.id}
            });
        for (int tick = 0; tick < 600; ++tick)
            gameplay_tick(state);
        const auto vessel = state.vessels().vessels.front();
        return std::pair{vessel.gas_temperature, glm::dot(vessel.linear_velocity, up)};
    };
    const auto [cooled, sinking] = run(static_cast<float>(hover), false);
    const auto [heated, rising]  = run(static_cast<float>(hover), true);
    const auto warmed            = run(0, true).first;
    fmt::print("Buoyancy: {:.0f} m3 of envelope at {:.0f}x lift carries the {:.0f} kg airship at {:.1f} K in air of {:.1f} K; after 10 s from there, burner off {:.1f} K and {:.2f} m/s upward, burner on {:.1f} K and {:.2f} m/s; "
               "from the air's temperature, burner on {:.1f} K\n",
               volume,
               p_gas->lift_multiplier,
               mass,
               hover,
               air.temperature,
               cooled,
               sinking,
               heated,
               rising,
               warmed);
}

// The upright airship at the gas temperature that carries it: coasting from 15 m/s forward while
// turning at 0.3 rad/s, drag slows both; with characters on both propellers at full throttle for
// 60 s, and one on the burner holding the gas there, it nears its top speed. Speeds are through the air.
auto run_drag_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto  air      = terrain_system::environment_at(seed, *found);
    const auto  up       = glm::vec3{-glm::normalize(air.gravity)};
    const auto  rotation = upright(up);
    const auto  forward  = rotation * glm::vec3{0, 0, -1};
    const auto  layout   = airship_layout();
    const auto& envelope = *std::ranges::find(layout.parts, part_named("gas_envelope"), &structure_part::kind);
    const auto* p_gas    = find_module<lifting_gas_envelope_module>(part_definition(envelope.kind));
    float       mass{};
    for (const auto& part : layout.parts)
        mass += part_mass(part);
    const auto                     hover   = static_cast<float>(air.pressure * p_gas->gas_molar_mass / (8.314462618 * (air.air_density - mass / (p_gas->lift_multiplier * part_geometry_of(envelope)->volume))));
    // The buoyancy command whose heat balances the gas's loss at that temperature.
    const auto&                    burner  = *std::ranges::find(layout.parts, part_named("burner"), &structure_part::kind);
    const auto                     density = air.pressure * p_gas->gas_molar_mass / (8.314462618 * hover);
    const auto                     trim    = static_cast<float>(density * part_geometry_of(envelope)->volume * p_gas->gas_specific_heat * (hover - air.temperature) / p_gas->cooling_seconds / find_module<burner_module>(part_definition(burner.kind))->heat_power);
    std::vector<structure_part_id> crewed;
    for (const auto& part : layout.parts)
        if (part.kind == part_named("propeller_engine"))
            crewed.push_back(part.id);
    crewed.push_back(burner.id);
    const auto run = [&](float speed, float turn, bool wz_crewed, int ticks) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 4, .next_item = 1};
        scenario.vessels.push_back({
            .id               = 1,
            .faction          = test_faction(1),
            .position         = *found,
            .rotation         = rotation,
            .linear_velocity  = wind_over(seed, *found) + forward * speed,
            .angular_velocity = up * turn,
            .layout           = layout,
            .commands         = {.throttle = 1, .buoyancy = trim},
            .gas_temperature  = hover
        });
        if (wz_crewed)
            for (character_walker_id id = 1; id <= 3; ++id) {
                const auto& part = *std::ranges::find(layout.parts, crewed[id - 1], &structure_part::id);
                scenario.character_walkers.push_back({.id = id, .faction = test_faction(1), .player = 1, .position = *found + glm::dvec3{rotation * (*seat_position(part, 0) + glm::vec3{0, -0.3f, 0})}, .linear_velocity = wind_over(seed, *found) + forward * speed});
            }
        in_one_group_sim(scenario, *found);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        if (wz_crewed)
            for (character_walker_id id = 1; id <= 3; ++id)
                state.submit_command(player, {
                                                 id,
                                                 take_seat_command{.character = id, .vessel = 1, .part = crewed[id - 1]}
                });
        for (int tick = 0; tick < ticks; ++tick)
            gameplay_tick(state);
        const auto vessel  = state.vessels().vessels.front();
        const auto  through = vessel.linear_velocity - wind_over(seed, vessel.position);
        return std::tuple{glm::length(through - up * glm::dot(through, up)), glm::dot(vessel.angular_velocity, up), glm::degrees(deterministic_math::asin(std::clamp(glm::dot(vessel.rotation * glm::vec3{0, 0, -1}, up), -1.0f, 1.0f))), glm::dot(vessel.linear_velocity, up)};
    };
    const auto [coasted, turning, coast_pitch, coast_climb] = run(15, 0.3f, false, 600);
    const auto [top, top_turning, top_pitch, top_climb]     = run(0, 0, true, 3600);
    fmt::print("Drag: coasting 10 s from 15 m/s and 0.300 rad/s, {:.2f} m/s and {:.3f} rad/s; both propellers manned at full throttle for 60 s from rest with the burner at {:.3f} buoyancy, {:.2f} m/s, nose {:.1f}° up, climbing {:.2f} m/s\n", coasted, turning, trim, top, top_pitch, top_climb);
}

// The upright airship, carried by its gas, flying forward through the air at 10 m/s with characters at the helm,
// on the ceiling rudder and on the starboard elevator: for 3 s hands off, holding yaw right and
// holding pitch up. The manned surfaces answer the command their placement turns the vessel by.
auto run_control_surface_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto  air      = terrain_system::environment_at(seed, *found);
    const auto  up       = glm::vec3{-glm::normalize(air.gravity)};
    const auto  rotation = upright(up);
    const auto  layout   = airship_layout();
    const auto& envelope = *std::ranges::find(layout.parts, part_named("gas_envelope"), &structure_part::kind);
    const auto* p_gas    = find_module<lifting_gas_envelope_module>(part_definition(envelope.kind));
    float       mass{};
    for (const auto& part : layout.parts)
        mass += part_mass(part);
    const auto                         hover = static_cast<float>(air.pressure * p_gas->gas_molar_mass / (8.314462618 * (air.air_density - mass / (p_gas->lift_multiplier * part_geometry_of(envelope)->volume))));
    // Helm, then the surface on the ceiling, then the one on the starboard (+x) side.
    std::vector<structure_part_id>     crewed{std::ranges::find(layout.parts, part_named("helm"), &structure_part::kind)->id};
    std::vector<const structure_part*> surfaces;
    for (const auto& part : layout.parts)
        if (part.kind == part_named("control_surface"))
            surfaces.push_back(&part);
    std::ranges::sort(surfaces, std::greater{}, [](const structure_part* p_part) { return p_part->position.y * 10 + p_part->position.x; });
    crewed.push_back(surfaces[0]->id);
    crewed.push_back(surfaces[1]->id);
    const auto run = [&](seat_input_values inputs) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 4, .next_item = 1};
        scenario.vessels.push_back({
            .id              = 1,
            .faction         = test_faction(1),
            .position        = *found,
            .rotation        = rotation,
            .linear_velocity = wind_over(seed, *found) + rotation * glm::vec3{0, 0, -10},
            .layout          = layout,
            .gas_temperature = hover
        });
        for (character_walker_id id = 1; id <= 3; ++id) {
            const auto& part   = *std::ranges::find(layout.parts, crewed[id - 1], &structure_part::id);
            const auto  handle = *seat_position(part, 0) + (id == 1 ? glm::vec3{0, 0, 0.4f} : glm::vec3{0, -0.3f, 0});
            scenario.character_walkers.push_back({
                .id              = id,
                .faction         = test_faction(1),
                .player          = 1,
                .position        = *found + glm::dvec3{rotation * handle},
                .linear_velocity = wind_over(seed, *found) + rotation * glm::vec3{0, 0, -10}
            });
        }
        in_one_group_sim(scenario, *found);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        uint64_t   sequence{};
        for (character_walker_id id = 1; id <= 3; ++id)
            state.submit_command(player, {
                                             ++sequence,
                                             take_seat_command{.character = id, .vessel = 1, .part = crewed[id - 1]}
            });
        gameplay_tick(state);
        size_t seated{};
        for (const auto& result : state.take_command_results(player))
            seated += result.status == command_status::applied;
        for (int tick = 0; tick < 180; ++tick) {
            state.submit_command(player, {
                                             ++sequence,
                                             control_character_walker_command{.character = 1, .seat_inputs = inputs}
            });
            gameplay_tick(state);
        }
        const auto vessel = state.vessels().vessels.front();
        return std::tuple{seated, glm::dot(vessel.angular_velocity, -(vessel.rotation * glm::vec3{0, 1, 0})), glm::dot(vessel.angular_velocity, vessel.rotation * glm::vec3{1, 0, 0})};
    };
    const auto [seated, still_yaw, still_pitch] = run({});
    const auto [_, yawed, yawed_pitch]          = run({
        .axes = {1, 0, 0, 0}
    });
    const auto [__, pitched_yaw, pitched]       = run({
        .axes = {0, 0, 0, 1}
    });
    fmt::print("Control surfaces: {} of 3 seats taken; after 3 s at 10 m/s, hands off {:.3f} rad/s right and {:.3f} rad/s up, yaw right {:.3f} and {:.3f}, pitch up {:.3f} and {:.3f}\n", seated, still_yaw, still_pitch, yawed, yawed_pitch, pitched_yaw, pitched);
}

// A character at the airship's helm holds Throttle for 1 s, then Pitch for 0.5 s and lets go:
// throttle is maintained and stays, pitch is momentary and returns to zero; both reach the vessel
// the tick after the helm is operated.
auto run_helm_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto        layout   = airship_layout();
    const auto&       helm     = *std::ranges::find(layout.parts, part_named("helm"), &structure_part::kind);
    const auto        handle   = *seat_position(helm, 0);
    const auto        rotation = upright(glm::vec3{-glm::normalize(terrain_system::environment_at(seed, *found).gravity)});
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = *found, .rotation = rotation, .layout = layout});
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = *found + glm::dvec3{rotation * (handle + glm::vec3{0, 0, 0.4f})}});
    in_one_group_sim(scenario, *found);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    state.submit_command(player, {
                                     ++sequence,
                                     take_seat_command{.character = 1, .vessel = 1, .part = helm.id}
    });
    gameplay_tick(state);
    const auto seated   = state.take_command_results(player).back().status;
    const auto commands = [&] { return state.vessels().vessels.front().commands; };
    const auto hold     = [&](int ticks, seat_input_values inputs) {
        for (int tick = 0; tick < ticks; ++tick) {
            state.submit_command(player, {
                                             ++sequence,
                                             control_character_walker_command{.character = 1, .seat_inputs = inputs}
            });
            gameplay_tick(state);
        }
    };
    hold(60, {
                 .axes = {0, 1, 0, 0}
    });
    const auto throttled = commands();
    hold(30, {
                 .axes = {0, 0, 0, 1}
    });
    const auto pitched = commands();
    hold(1, {});
    const auto released = commands();
    fmt::print("Helm: taking it: result {}; after holding Throttle 1 s throttle {:.3f}; holding Pitch, pitch {:.2f} and throttle {:.3f}; let go, pitch {:.2f} and throttle {:.3f}\n",
               static_cast<int>(seated),
               throttled.throttle,
               pitched.pitch,
               pitched.throttle,
               released.pitch,
               released.throttle);
}

// Without the debug free camera: a new character appears at the world spawn whatever position the
// command names; building needs one of the player's characters within build reach; digging,
// spawning items and removing whole vessels are refused.
auto run_character_building_check(uint64_t seed) -> void {
    game_state        state(seed, false, {}, {}, {}, k_free_construction);
    const auto        spawn = state.world_spawn();
    const auto        up    = -glm::normalize(glm::vec3{terrain_system::environment_at(seed, spawn).gravity});
    const auto        side  = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9f ? glm::vec3{0, 1, 0} : glm::vec3{1, 0, 0}));
    vessel_checkpoint scenario{.next_vessel = 2, .next_character_walker = 1, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = spawn + glm::dvec3{side * 60.0f}, .layout = frame_layout()});
    in_one_group_sim(scenario, spawn);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    const auto created = run(spawn_character_walker_command{spawn + glm::dvec3{up * 1000.0f}});
    for (int tick = 0; tick < 120; ++tick)
        gameplay_tick(state);
    const auto                  walkers = state.vessels().character_walkers;
    const auto                  stood   = walkers.empty() ? glm::dvec3{} : walkers.front().position;
    const auto                  frame   = frame_layout().parts.front();
    std::vector<command_status> statuses;
    statuses.push_back(run(spawn_vessel_command{.position = stood - glm::dvec3{side * 60.0f}, .part = frame}));
    statuses.push_back(run(spawn_vessel_command{.position = stood + glm::dvec3{side * 3.0f + up * 1.0f}, .part = frame}));
    statuses.push_back(run(remove_part_command{.vessel = 1, .revision = state.vessels().vessels.front().layout_revision, .part = 1}));
    statuses.push_back(run(terraform_command{.center = stood, .radius = 1}));
    statuses.push_back(run(spawn_item_command{
        .destination = {{container_kind::character_walker, walkers.empty() ? 0 : walkers.front().id}, 3},
        .kind        = item_named("white_metal_shards")
    }));
    statuses.push_back(run(despawn_vessel_command{1}));
    std::string listed;
    for (const auto status : statuses)
        listed += fmt::format("{}{}", listed.empty() ? "" : ", ", static_cast<int>(status));
    fmt::print("Character building: creating a character 1 km above the spawn: result {}, standing {:.1f} m from the spawn after 2 s; new vessels 60 m and 3 m away, removing a part 60 m away, digging, spawning an item, removing a vessel: {}; {} vessels\n",
               static_cast<int>(created),
               glm::length(stood - spawn),
               listed,
               state.vessels().vessels.size());
}

// Two players found their factions. Seat access follows the owner's stance, player factions
// may not turn hostile without PVP, the player character limit holds, an invitation moves a
// player and its characters, and the roster survives a save round trip. Then the identity proof
// and the seeded monoliths.
auto run_faction_check(uint64_t seed) -> void {
    const auto found = airship_check_location(seed);
    if (!found)
        return;
    const auto        layout    = airship_layout();
    const auto        propeller = std::ranges::find(layout.parts, part_named("propeller_engine"), &structure_part::kind)->id;
    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 3, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = *found, .layout = layout});
    scenario.character_walkers.push_back({
        .id       = 1,
        .faction  = test_faction(2),
        .player   = 2,
        .position = *found + glm::dvec3{0, -0.25, 2.7}
    });
    in_one_group_sim(scenario, *found);
    add_test_players(scenario, 2);
    state.restore_world(scenario, {});
    const auto                    first = state.register_player(test_identity(1)), second = state.register_player(test_identity(2));
    std::map<player_id, uint64_t> sequences;
    const auto                    run = [&](player_id player, game_command command) {
        state.submit_command(player, {++sequences[player], std::move(command)});
        gameplay_tick(state);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_status::count : results.back().status;
    };
    std::vector<command_status> statuses;
    statuses.push_back(run(second, take_seat_command{.character = 1, .vessel = 1, .part = propeller}));
    statuses.push_back(run(first, set_faction_stance_command{test_faction(2), faction_stance::allied}));
    statuses.push_back(run(second, take_seat_command{.character = 1, .vessel = 1, .part = propeller}));
    statuses.push_back(run(first, set_faction_stance_command{test_faction(2), faction_stance::hostile}));
    statuses.push_back(run(first, set_faction_stance_command{1, faction_stance::hostile}));
    for (int i = 0; i < 3; ++i)
        statuses.push_back(run(second, spawn_character_walker_command{
                                           *found + glm::dvec3{4.0 * (i + 1), 20, 0}
        }));
    statuses.push_back(run(first, invite_to_faction_command{second}));
    statuses.push_back(run(second, accept_faction_invitation_command{test_faction(1)}));
    const auto joined     = state.factions();
    const auto walkers    = state.vessels().character_walkers;
    const bool wz_carried = std::ranges::all_of(walkers, [](const auto& walker) { return walker.faction == test_faction(1); });
    statuses.push_back(run(second, leave_faction_command{}));
    statuses.push_back(run(first, leave_faction_command{}));
    std::string listed;
    for (const auto status : statuses)
        listed += fmt::format("{}{}", listed.empty() ? "" : ", ", static_cast<int>(status));
    const auto count_player_factions = [](const faction_roster& roster) { return std::ranges::count(roster.factions, false, &faction_state::wz_npc); };
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    const auto roster = state.factions(), restored_roster = restored.factions();
    const bool wz_same = serial::to_binary(roster.factions) == serial::to_binary(restored_roster.factions) && roster.players.size() == restored_roster.players.size() &&
                         std::ranges::equal(roster.players, restored_roster.players, {}, &faction_player::faction, &faction_player::faction);
    fmt::print("Factions: command results {} (applied {}, not owner {}, PVP off {}, character limit {}, alone {}); after joining {} player factions, characters moved {}; "
               "after leaving {}; save round trip {}\n",
               listed,
               static_cast<int>(command_status::applied),
               static_cast<int>(command_status::not_owner),
               static_cast<int>(command_status::player_versus_player_disabled),
               static_cast<int>(command_status::player_character_limit),
               static_cast<int>(command_status::invalid_payload),
               count_player_factions(joined),
               wz_carried ? "too" : "not",
               count_player_factions(roster),
               wz_same ? "equal" : "differs");

    const net::client_signing_key key{.seed = {7}};
    const player_identity         identity{net::public_key_of(key), "proof"};
    const auto                    nonce     = net::random_identity_challenge();
    const auto                    signature = net::sign_identity_challenge(key, nonce, identity);
    auto                          other     = identity;
    other.profile                           = "other";
    fmt::print("Identity proof: accepted {}, for another profile {}, for another challenge {}, for the local key {}\n",
               net::check_identity_proof(nonce, identity, signature),
               net::check_identity_proof(nonce, other, signature),
               net::check_identity_proof(net::random_identity_challenge(), identity, signature),
               net::check_identity_proof(nonce, local_player_identity(), signature));

    const auto  npc       = generate_npc_factions(seed);
    const auto  monoliths = generate_faction_monoliths(seed);
    std::string placed;
    for (const auto& monolith : monoliths) {
        const glm::dvec3 base  = monolith.center - glm::dvec3{
                                                       monolith.rotation * glm::vec3{0, k_faction_monolith_half_extent.y - 0.5f, 0}
        };
        placed                += fmt::format("{}{} at {:.0f} m, base {}", placed.empty() ? "" : "; ", faction_name(state.factions(), monolith.faction), glm::length(monolith.center), terrain_system::generated_signed_distance(seed, base, 0) < 0 ? "in rock" : "in the air");
    }
    fmt::print("NPC factions: {}; monoliths: {}\n", npc.size(), placed);
}

// Readings along a ray from the first link's axis out through its surface into open space.
// Deposits around a link surface: placement repeats exactly, finite deposits sit in the ground and
// cores are wrapped in rock. A character empties some of the nearest deposit by hand, a resting
// core drill fills a crate, and both survive a save round trip.
// Biomes over a 16 km square of a link surface: each biome's share 100 m above, at the surface, and
// 100 m and 300 m down, how far a biome runs along the surface before another begins, the cost of
// terrain_color, and how far coarser mesh surfaces lie off the LOD0 one and whether they keep its biome.
auto run_biome_check(uint64_t seed) -> void {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    const auto  side   = glm::cross(along, out);
    double      radius = 0;
    while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + out * radius, 0) < 0)
        radius += 1;

    const auto&                                         biomes = game_content().biomes;
    std::vector<size_t>                                 counts(biomes.size());
    size_t                                              samples = 0, changes = 0, neighbours = 0, repeated = 0;
    std::vector<glm::dvec3>                             points;
    std::vector<std::pair<double, double>>              elevations;
    std::vector<size_t>                                 link_counts(game_content().biomes.size());
    constexpr int                                       k_steps = 101;
    constexpr double                                    k_step  = 160.0;
    std::vector<std::optional<biome>>                   grid(k_steps * k_steps);
    constexpr std::array                                k_mesh_lods{3, 6, 9, 12};
    std::array<std::vector<double>, k_mesh_lods.size()> lod_offsets;
    std::array<size_t, k_mesh_lods.size()>              lod_same{}, lod_same_layer{};
    for (int i = 0; i < k_steps; ++i)
        for (int j = 0; j < k_steps; ++j) {
            const double angle   = (j - k_steps / 2) * k_step / radius;
            const auto   start   = axis + along * ((i - k_steps / 2) * k_step) + (out * deterministic_math::cos(angle) + side * deterministic_math::sin(angle)) * radius;
            const auto   surface = terrain_system::project_to_generated_surface(seed, start, 0.5, 16);
            if (!surface)
                continue;
            const auto found                            = biome_at(seed, *surface, biome_depth(seed, *surface));
            repeated                                   += biome_at(seed, *surface, biome_depth(seed, *surface)) == found;
            grid[static_cast<size_t>(i * k_steps + j)]  = found;
            ++counts[found.value];
            ++samples;
            points.push_back(*surface);
            const auto normal = glm::normalize(terrain_system::generated_gradient(seed, *surface, 0.5));
            for (size_t l = 0; l < k_mesh_lods.size(); ++l) {
                double t = 0;
                for (int step = 0; step < 12; ++step)
                    t -= terrain_system::generated_signed_distance(seed, *surface + normal * t, k_mesh_lods[l]);
                const auto mesh_point = *surface + normal * t;
                const auto lod0_depth = biome_depth(seed, mesh_point);
                lod_offsets[l].push_back(std::abs(lod0_depth));
                lod_same[l]       += biome_at(seed, mesh_point, biome_mesh_depth(seed, mesh_point, k_mesh_lods[l])) == found;
                lod_same_layer[l] += biome_layer_at(lod0_depth) == biome_layer::surface;
            }
            for (const double offset : {100.0, -100.0, -300.0}) {
                const auto point = *surface + normal * offset;
                ++counts[biome_at(seed, point, biome_depth(seed, point)).value];
            }
        }
    for (int i = 0; i < k_steps; ++i)
        for (int j = 0; j + 1 < k_steps; ++j)
            for (const auto [a, b] : {
                     std::pair{grid[static_cast<size_t>(i * k_steps + j)], grid[static_cast<size_t>(i * k_steps + j + 1)]  },
                     std::pair{grid[static_cast<size_t>(j * k_steps + i)], grid[static_cast<size_t>((j + 1) * k_steps + i)]}
            })
                if (a && b) {
                    ++neighbours;
                    changes += *a != *b;
                }
    std::string shares;
    for (size_t b = 0; b < biomes.size(); ++b)
        shares += fmt::format("{}{} {:.0f}%", b ? ", " : "", biomes[b].name, 100.0 * static_cast<double>(counts[b]) / static_cast<double>(std::max<size_t>(samples, 1)));
    const auto start = std::chrono::steady_clock::now();
    glm::vec3  sum{};
    for (const auto& point : points)
        sum += terrain_color(seed, point, 0);
    const auto   mean   = sum / static_cast<float>(std::max<size_t>(points.size(), 1));
    const double micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / static_cast<double>(std::max<size_t>(points.size(), 1));
    fmt::print("Biomes: {} surface points, each layer 100 m up, at the surface, 100 m and 300 m down: {}; picked identically twice {}; a biome runs {:.0f} m on average; terrain_color {:.1f} us a vertex, mean colour {:.2f} {:.2f} {:.2f}\n",
               samples,
               shares,
               repeated == samples ? "yes" : "NO",
               changes ? k_step * static_cast<double>(neighbours) / static_cast<double>(changes) : 0.0,
               micros,
               mean.x,
               mean.y,
               mean.z);
    // Snow by the climate a point would have at the datum: [hot, warm, cold][all, low, high] as snow and total.
    const auto                                        snow = std::ranges::find(biomes, std::string_view{"snow"}, &biome_definition::editor_name);
    std::array<std::array<std::pair<int, int>, 3>, 3> snow_by_climate{};
    for (size_t l = 0; l < std::min<size_t>(links.links.size(), 300); ++l)
        for (int k = 0; k < 8; ++k) {
            const auto& ends      = links.links[l];
            const auto  direction = glm::normalize(ends[1] - ends[0]);
            const auto  normal    = glm::normalize(glm::cross(direction, glm::dvec3{deterministic_math::sin(l * 2.4 + k * 0.8), deterministic_math::cos(l * 2.4 + k * 0.8), deterministic_math::sin(l * 1.3 + k)}));
            const auto  surface   = terrain_system::project_to_generated_surface(seed, glm::mix(ends[0], ends[1], 0.3 + 0.05 * k) + normal * radius, 2.0, 24);
            if (!surface)
                continue;
            const double elevation           = biome_elevation(seed, *surface);
            const auto   found               = biome_at(seed, *surface, biome_depth(seed, *surface));
            const double surface_temperature = biome_climate_at(seed, *surface, biome_depth(seed, *surface)).temperature;
            elevations.push_back({elevation, surface_temperature - 273.15});
            ++link_counts[found.value];
            const double datum   = surface_temperature + elevation * k_biome_lapse_rate - 273.15;
            const int    climate = datum >= 35 ? 0 : datum >= 5 ? 1
                                                                : 2;
            const bool   snowy   = snow != biomes.end() && found.value == static_cast<size_t>(snow - biomes.begin());
            for (const int band : {0, elevation < -1000 ? 1 : elevation > 2000 ? 2
                                                                               : -1})
                if (band >= 0) {
                    snow_by_climate[climate][band].first  += snowy;
                    snow_by_climate[climate][band].second += 1;
                }
        }
    const auto share = [](std::pair<int, int> counts) { return counts.second ? fmt::format("{:.0f}% of {}", 100.0 * counts.first / counts.second, counts.second) : std::string{"none"}; };
    fmt::print("  Snow by datum climate: hot (35 C and up) {}, above 2 km {}; warm {}, below -1 km {}, above 2 km {}; cold (under 5 C) {}, below -1 km {}\n",
               share(snow_by_climate[0][0]),
               share(snow_by_climate[0][2]),
               share(snow_by_climate[1][0]),
               share(snow_by_climate[1][1]),
               share(snow_by_climate[1][2]),
               share(snow_by_climate[2][0]),
               share(snow_by_climate[2][1]));
    std::string link_shares;
    for (size_t b = 0; b < biomes.size(); ++b)
        if (link_counts[b])
            link_shares += fmt::format(", {} {:.0f}%", biomes[b].name, 100.0 * static_cast<double>(link_counts[b]) / static_cast<double>(elevations.size()));
    if (!elevations.empty()) {
        const auto percentiles = [&](auto member, std::string_view unit) {
            std::vector<double> values;
            for (const auto& entry : elevations)
                values.push_back(entry.*member);
            std::ranges::sort(values);
            const auto at = [&](double fraction) { return values[static_cast<size_t>(fraction * static_cast<double>(values.size() - 1))]; };
            return fmt::format("{:.0f}, {:.0f}, {:.0f}, {:.0f}, {:.0f} {}", at(0), at(0.05), at(0.5), at(0.95), at(1), unit);
        };
        fmt::print("  At {} link surface points (lowest, 5%, median, 95%, highest): surface elevation {}, air temperature {}{}\n",
                   elevations.size(),
                   percentiles(&std::pair<double, double>::first, "m"),
                   percentiles(&std::pair<double, double>::second, "C"),
                   link_shares);
    }
    for (size_t l = 0; l < k_mesh_lods.size(); ++l) {
        auto& offsets = lod_offsets[l];
        std::ranges::sort(offsets);
        const auto at = [&](double fraction) { return offsets.empty() ? 0.0 : offsets[static_cast<size_t>(fraction * static_cast<double>(offsets.size() - 1))]; };
        fmt::print("  LOD{} mesh surface: {:.0f} m off the LOD0 surface at the median, {:.0f} m at the 95th percentile, {:.0f} m at most; in the LOD0 surface layer {:.0f}%; same biome as the LOD0 point {:.0f}%\n",
                   k_mesh_lods[l],
                   at(0.5),
                   at(0.95),
                   at(1.0),
                   100.0 * static_cast<double>(lod_same_layer[l]) / static_cast<double>(std::max<size_t>(samples, 1)),
                   100.0 * static_cast<double>(lod_same[l]) / static_cast<double>(std::max<size_t>(samples, 1)));
    }
}

// Tree cells at link surface points: trees per hectare by biome, taking a cell crossed by flat ground
// as 0.1024 ha, how long placing a cell takes, and whether placing twice agrees.
auto run_tree_check(uint64_t seed) -> void {
    const auto                             junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto                             links     = terrain_system::generate_links(seed, junctions);
    const auto&                            biomes    = game_content().biomes;
    std::vector<std::pair<size_t, size_t>> by_biome(biomes.size()); // Trees and cells.
    std::set<tree_cell_id>                 seen;
    size_t                                 trees = 0, agreed = 0;
    double                                 total_ms = 0, slowest_ms = 0;
    for (size_t l = 0; l < std::min<size_t>(links.links.size(), 300); ++l)
        for (int k = 0; k < 8; ++k) {
            const auto& ends      = links.links[l];
            const auto  direction = glm::normalize(ends[1] - ends[0]);
            const auto  normal    = glm::normalize(glm::cross(direction, glm::dvec3{deterministic_math::sin(l * 2.4 + k * 0.8), deterministic_math::cos(l * 2.4 + k * 0.8), deterministic_math::sin(l * 1.3 + k)}));
            double      radius    = 0;
            const auto  axis      = glm::mix(ends[0], ends[1], 0.3 + 0.05 * k);
            while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + normal * radius, 0) < 0)
                radius += 4;
            const auto surface = terrain_system::project_to_generated_surface(seed, axis + normal * radius, 2.0, 24);
            if (!surface)
                continue;
            const auto cell = tree_cell_of(*surface);
            if (!seen.insert(cell).second)
                continue;
            (void)terrain_system::environment_at(seed, tree_cell_origin(cell) + glm::dvec3{k_tree_cell / 2});
            const auto   start       = std::chrono::steady_clock::now();
            const auto   found       = trees_in_cell(seed, cell);
            const double ms          = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            total_ms                += ms;
            slowest_ms               = std::max(slowest_ms, ms);
            const auto again         = trees_in_cell(seed, cell);
            agreed                  += std::ranges::equal(found, again, [](const tree& a, const tree& b) { return a.id == b.id && a.species == b.species && a.base == b.base && a.height == b.height; });
            trees                   += found.size();
            const auto picked        = biome_at(seed, *surface, biome_depth(seed, *surface)).value;
            by_biome[picked].first  += found.size();
            by_biome[picked].second += 1;
        }
    std::string shares;
    for (size_t b = 0; b < biomes.size(); ++b)
        if (by_biome[b].second)
            shares += fmt::format(", {} {:.0f} of {:.0f}", biomes[b].name, static_cast<double>(by_biome[b].first) / (0.1024 * static_cast<double>(by_biome[b].second)), biomes[b].tree_density);
    fmt::print("Trees: {} cells at link surface points, {} trees; per hectare against the biome's density{}; placing a cell {:.2f} ms on average, {:.1f} ms at most; placed identically twice {}\n",
               seen.size(),
               trees,
               shares,
               total_ms / static_cast<double>(std::max<size_t>(seen.size(), 1)),
               slowest_ms,
               agreed == seen.size() ? "yes" : "NO");
}

auto run_deposit_check(uint64_t seed) -> void {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    double      radius = 0;
    while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + out * radius, 0) < 0)
        radius += 1;
    const auto surface = axis + out * radius;
    const auto solid   = [&](glm::dvec3 point) { return terrain_system::generated_signed_distance(seed, point, 0) < 0; };

    std::vector<deposit> finite, cores;
    size_t               repeated = 0, buried = 0, wrapped = 0;
    for (const auto& [kind, reach, p_found] : {
             std::tuple{deposit_class::finite, 400.0,  &finite},
             std::tuple{deposit_class::core,   8000.0, &cores }
    })
        for (const auto cell : deposit_cells_near(surface, reach, kind))
            if (const auto found = deposit_at(seed, cell)) {
                p_found->push_back(*found);
                const auto again  = deposit_at(seed, cell);
                repeated         += again && serial::to_binary(*again) == serial::to_binary(*found);
            }
    for (const auto& d : finite)
        buried += solid(d.center) && solid(d.center + glm::dvec3{
                                                          d.rotation * glm::vec3{0, -0.5f, 0}
        } *
                                                          static_cast<double>(d.radius));
    for (const auto& d : cores)
        wrapped += std::ranges::all_of(std::array{
                                           glm::vec3{1,  0,  0 },
                                           glm::vec3{-1, 0,  0 },
                                           glm::vec3{0,  1,  0 },
                                           glm::vec3{0,  -1, 0 },
                                           glm::vec3{0,  0,  1 },
                                           glm::vec3{0,  0,  -1}
        },
                                       [&](glm::vec3 direction) { return solid(d.center + glm::dvec3{direction} * (d.radius + 2.0)); });
    fmt::print("Deposits: {} finite within 400 m and {} cores within 8 km of a link surface; {} placed identically twice, {} finite buried at their base, {} cores wrapped in rock\n",
               finite.size(),
               cores.size(),
               repeated,
               buried,
               wrapped);
    std::map<std::string, size_t> v_grades;
    float                         easiest = 0, hardest = 100;
    size_t                        graded = 0;
    for (const auto* p_found : {&finite, &cores})
        for (const auto& d : *p_found)
            if (!d.content.traits.material.composition.empty()) {
                ++graded;
                ++v_grades[deposit_grade_text(d).substr(0, deposit_grade_text(d).find(" · "))];
                easiest = std::max(easiest, d.ease);
                hardest = std::min(hardest, d.ease);
            }
    fmt::print("Deposit grades: {} of {} graded in {} compositions, ease {:.2f} to {:.2f}\n", graded, finite.size() + cores.size(), v_grades.size(), hardest, easiest);
    const auto by_hand = std::ranges::find_if(finite, [](const deposit& d) { return std::ranges::contains(character_walker_capabilities_of().bare_hands.resources, d.resource, [](const auto& reference) { return reference.index; }); });
    if (by_hand == finite.end() || cores.empty())
        return;

    const auto count_kind = [](const std::vector<inventory_instance>& inventories, item_kind kind) {
        uint64_t total = 0;
        for (const auto& inventory : inventories)
            for (const auto& stack : inventory.content)
                total += stack.kind == kind ? stack.count : 0;
        return total;
    };
    const auto& nearest = *by_hand;
    const auto  up      = glm::dvec3{
        nearest.rotation * glm::vec3{0, 1, 0}
    };
    auto tools = *empty_inventories(container_kind::character_walker);
    if (!inventory_deliver(inventory_definitions_of(container_kind::character_walker), tools, new_item_stack(item_named("hand_extractor"), 1)))
        throw std::logic_error("a character cannot hold a hand extractor");

    // The rig stands on the ground above the core, upright in its gravity, with the crate beside the drill.
    const auto& core      = cores.front();
    const auto  ground_up = -glm::normalize(terrain_system::environment_at(seed, core.center).gravity);
    double      depth     = 0;
    while (depth < 200 && solid(core.center + ground_up * depth))
        depth += 0.25;
    layout_welder   rig;
    const auto      hull     = rig.hull_on_frame();
    const auto      drill_id = rig.snap(part_named("core_drill"), hull, 2, 0);
    const auto&     drill    = *std::ranges::find(rig.layout.parts, drill_id, &structure_part::id);
    const glm::vec3 rig_up{ground_up};
    const auto      rig_turn = view_toward(glm::cross(rig_up, std::abs(rig_up.x) < 0.9f ? glm::vec3{1, 0, 0} : glm::vec3{0, 0, 1}), rig_up);
    const auto      rig_at   = core.center + ground_up * (depth + 3.0);
    const auto      crate_at = rig_at + glm::dvec3{
                                            rig_turn * (drill.position - drill.rotation * glm::vec3{0, 0, 1.0f})};

    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 3, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.vessels.push_back({.id       = 1,
                                .faction  = test_faction(1),
                                .position = rig_at,
                                .rotation = rig_turn,
                                .layout   = rig.layout});
    scenario.vessels.push_back({.id = 2, .faction = test_faction(1), .position = crate_at, .rotation = rig_turn, .layout = crate_layout()});
    scenario.character_walkers.push_back({.id          = 1,
                                          .faction     = test_faction(1),
                                          .player      = 1,
                                          .position    = nearest.center + up * (static_cast<double>(nearest.radius) + 1.0),
                                          .inventories = tools});
    in_one_group_sim(scenario, nearest.center);
    scenario.groups_sim.push_back({.id = 2, .origin = rig_at});
    scenario.next_group_sim       = 3;
    scenario.vessels[0].group_sim = 2;
    scenario.vessels[1].group_sim = 2;
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    // A basket dropped beside the character takes what its pockets cannot.
    uint64_t   sequence{};
    for (const game_command& command : std::array<game_command, 2>{
             spawn_item_command{.destination = {{container_kind::character_walker, 1}, 4}, .kind = item_named("basket")},
             drop_item_command{.character = 1, .source = {{container_kind::character_walker, 1}, 4}, .stack = 0, .kind = item_named("basket"), .count = 1}
    }) {
        state.submit_command(player, {++sequence, command});
        gameplay_tick(state);
    }
    state.submit_command(player, {
                                     ++sequence,
                                     gather_command{.character = 1, .target = nearest.id}
    });
    for (int tick = 0; tick < 400; ++tick)
        gameplay_tick(state);
    const auto after    = state.vessels();
    const auto ore      = nearest.content.kind;
    const auto core_ore = core.content.kind;
    const auto saved    = state.save_vessels();
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(saved, {});
    uint64_t in_basket{};
    for (const auto& vessel : after.vessels)
        if (vessel.inventories && vessel.posed->parts.front().kind == part_named("basket"))
            in_basket += count_kind(vessel.inventories->front().inventories, ore);
    fmt::print("Deposits: by hand, {} of {} {} taken, {} carried, {} in the dropped basket; core drill put {} {} in the crate; after a save round trip {} taken, deposits, characters and vessels saved again {}\n", state.deposit_taken(nearest.id), nearest.content.count, item_definition_of(ore).name, count_kind(*after.character_walkers.front().inventories, ore), in_basket, [&] { const auto crate_vessel = std::ranges::find(after.vessels, vessel_id{2}, &vessel_state::id); return crate_vessel->inventories ? count_kind(crate_vessel->inventories->front().inventories, core_ore) : 0; }(), item_definition_of(core_ore).name, restored.deposit_taken(nearest.id), [&] {
                   const auto again = restored.save_vessels();
                   return serial::to_binary(again.deposits) == serial::to_binary(saved.deposits) && serial::to_binary(again.character_walkers) == serial::to_binary(saved.character_walkers) &&
                          serial::to_binary(again.vessels) == serial::to_binary(saved.vessels); }() ? "equal" : "differ");
}

// A character, a crate and a small vessel dropped 3 m above a link surface come to rest on its
// colliders; digging under the crate drops it into the hole. Serial and parallel stepping must
// hash equal.
// The generated surface beside the first link: a point on it, gravity's up there and the link's direction.
struct link_surface {
    glm::dvec3 surface, up, along;
};
auto find_link_surface(uint64_t seed) -> std::optional<link_surface> {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return std::nullopt;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    double      radius = 0;
    while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + out * radius, 0) < 0)
        radius += 1;
    const auto surface = axis + out * radius;
    return link_surface{surface, -glm::normalize(terrain_system::environment_at(seed, surface).gravity), along};
}

// A windmill facing the wind on one foundation drives an excavator on the next, beside a finite
// deposit, for 40 s; a save in the middle goes on the same. Then a crate resting on the ground
// stays put for 10 s, while one falling from 200 m is carried along by the wind.
auto run_windmill_check(uint64_t seed) -> void {
    const auto site = find_link_surface(seed);
    if (!site)
        return;
    std::optional<deposit> found;
    for (const auto cell : deposit_cells_near(site->surface, 200, deposit_class::finite))
        if (!found)
            found = deposit_at(seed, cell);
    if (!found)
        return;
    const auto up   = glm::vec3{site->up};
    const auto turn = view_toward(-glm::normalize(wind_over(seed, found->center + site->up * 10.0)), up);

    layout_welder rig;
    rig.layout.welds.clear();
    rig.layout.parts = {
        {.id = 1, .kind = part_named("foundation")}
    };
    rig.layout.revision  = 1;
    const auto half_turn = glm::quat{0, 0, 1, 0};
    rig.weld({
        .kind     = part_named("foundation"),
        .position = {0, 0, 3}
    });
    const auto                 excavator = rig.weld({
        .kind     = part_named("excavator"),
        .position = {0, 1.05f, 3},
        .rotation = half_turn
    });
    // Last, so that a transmission still naming it after its removal crashes.
    const auto                 windmill  = rig.weld({
        .kind     = part_named("windmill"),
        .position = {0, 3.3f, 0}
    });
    const structure_connection shaft{{{{windmill, 0}, {excavator, 0}}}};
    const auto                 problem = check_connection(rig.layout, shaft, world_engine_settings{}.connections_per_vessel);
    rig.layout.connections.push_back(shaft);

    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 2, .next_player = 2, .next_item = 1};
    scenario.vessels.push_back({.id = 1, .faction = test_faction(1), .position = found->center - glm::dvec3{turn * glm::vec3{0, 1.05f, 5.5f + found->radius}}, .rotation = turn, .layout = rig.layout});
    in_one_group_sim(scenario, found->center);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto run = [](game_state& target, int ticks) {
        for (int tick = 0; tick < ticks; ++tick)
            gameplay_tick(target);
    };
    const auto reading = [&](const game_state& from) {
        const auto  vessel = from.vessels().vessels.front();
        const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, excavator) : nullptr;
        return fmt::format("{:.3f} rad/s, {} taken, {} in its output, {:.1f} J toward the next", rotor_speed(*vessel.layout, vessel.shafts, windmill).value_or(0), from.deposit_taken(found->id), p_held ? inventory_loose_count(p_held->inventories, found->content.kind) : 0, vessel.excavators.empty() ? 0.0f : vessel.excavators.front().work);
    };
    run(state, 1200);
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
    run(state, 1200);
    run(restored, 1200);
    const auto turned = reading(state);
    const auto rotor  = state.vessels().vessels.front().position + glm::dvec3{
                                                                       turn * glm::vec3{0, 6.3f, 0}
    };

    const auto player = state.register_player(test_identity(1));
    state.submit_command(player, {
                                     1,
                                     remove_part_command{1, state.vessels().vessels.front().layout_revision, windmill}
    });
    run(state, 60);
    const auto results = state.take_command_results(player);
    const auto removed = fmt::format("result {}, {} parts and {} turning left", results.empty() ? -1 : static_cast<int>(results.back().status), state.vessels().vessels.front().layout->parts.size(), state.vessels().vessels.front().shafts.speeds.size());

    game_state        crates(seed, false, k_debug_control_modes);
    vessel_checkpoint dropped{.next_vessel = 3, .next_player = 2, .next_item = 1};
    for (const auto& [id, height] : {
             std::pair{1, 1.0  },
             std::pair{2, 200.0}
    })
        dropped.vessels.push_back({.id = static_cast<vessel_id>(id), .faction = test_faction(1), .position = site->surface + site->up * height, .rotation = turn, .layout = crate_layout()});
    in_one_group_sim(dropped, site->surface);
    add_test_players(dropped, 1);
    crates.restore_world(dropped, {});
    const auto blowing = glm::normalize(wind_over(seed, site->surface + site->up * 200.0));
    run(crates, 180);
    const auto before = crates.vessels();
    run(crates, 600);
    fmt::print("Windmill: shaft {}; wind {:.2f} m/s at the rotor, {:.2f} 1 m, {:.2f} 10 m and {:.2f} 200 m above the ground; after 40 s {} ({} holds {}); saved at 20 s and continued {}; removing the turning windmill: {}; a crate on the ground moved {:.3f} m in 10 s, one falling for 3 s drifts at {:.2f} m/s along the wind\n",
               problem == connection_problem::none ? std::string_view{"allowed"} : connection_problem_text(problem),
               glm::length(wind_over(seed, rotor)),
               glm::length(wind_over(seed, site->surface + site->up * 1.0)),
               glm::length(wind_over(seed, site->surface + site->up * 10.0)),
               glm::length(wind_over(seed, site->surface + site->up * 200.0)),
               turned,
               deposit_name(*found),
               found->content.count,
               reading(restored) == turned ? "the same" : reading(restored),
               removed,
               glm::distance(before.vessels[0].position, crates.vessels().vessels[0].position),
               glm::dot(before.vessels[1].linear_velocity, blowing));
}


// A character beside the trunk nearest a link surface snaps it off by hand, with a basket dropped beside it.
auto run_tree_snapping_check(uint64_t seed) -> void {
    const auto site = find_link_surface(seed);
    if (!site)
        return;
    std::optional<tree> nearest;
    const auto          center = tree_cell_of(site->surface);
    for (int64_t z = -4; z <= 4; ++z)
        for (int64_t y = -4; y <= 4; ++y)
            for (int64_t x = -4; x <= 4; ++x)
                for (const auto& value : trees_in_cell(seed, {center.x + x, center.y + y, center.z + z}))
                    if (tree_snap_count(value) && (!nearest || glm::distance(value.base, site->surface) < glm::distance(nearest->base, site->surface)))
                        nearest = value;
    if (!nearest) {
        fmt::print("Tree snapping: no tree near a link surface\n");
        return;
    }
    const glm::dvec3 up{nearest->up};
    const auto       side   = glm::normalize(glm::cross(up, std::abs(up.x) < 0.9 ? glm::dvec3{1, 0, 0} : glm::dvec3{0, 0, 1}));
    const auto       ground = terrain_system::project_to_generated_surface(seed, nearest->base + up * 2.0 + side * (nearest->trunk_radius + 0.7), 0.1, 8);
    if (!ground)
        return;

    game_state        state(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = *ground + up * 1.0});
    in_one_group_sim(scenario, *ground);
    add_test_players(scenario, 1);
    state.restore_world(scenario, {});
    const auto player = state.register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state);
    };
    const auto own      = [](uint8_t index) { return inventory_address{
                                                  {container_kind::character_walker, 1},
                                                  index
 }; };
    const auto snap_for = [&](int ticks) {
        run(gather_command{.character = 1, .target = nearest->id});
        for (int tick = 1; tick < ticks; ++tick)
            gameplay_tick(state);
        return state.tree_snapped(nearest->id);
    };
    const auto stopped = [&] { return state.vessels().character_walkers.front().extract ? "no" : "yes"; };
    run(spawn_item_command{.destination = own(4), .kind = item_named("basket")});
    run(drop_item_command{.character = 1, .source = own(4), .stack = 0, .kind = item_named("basket"), .count = 1});
    run(spawn_item_command{.destination = own(3), .kind = item_named("hand_extractor")});
    run(hold_item_command{
        .character = 1,
        .hand      = hand_side::main,
        .item      = held_item{own(3), item_named("hand_extractor")}
    });
    const auto holding         = snap_for(120);
    const auto holding_stopped = stopped();
    run(hold_item_command{.character = 1, .hand = hand_side::main});
    const auto before_moving = snap_for(90);
    run(control_character_walker_command{
        .character       = 1,
        .move            = {0, 0, 0.5f},
        .reference_epoch = state.vessels().character_walkers.front().reference_epoch
    });
    const auto moving_stopped = stopped();
    const auto snapped        = snap_for(2400);
    const auto full_stopped   = stopped();

    const auto count_kind = [](const std::vector<inventory_instance>& inventories, std::string_view name) {
        uint64_t total = 0;
        for (const auto& inventory : inventories)
            for (const auto& stack : inventory.content)
                total += stack.kind == item_named(name) ? stack.count : 0;
        return total;
    };
    const auto                      after = state.vessels();
    std::vector<inventory_instance> basket;
    for (const auto& vessel : after.vessels)
        if (vessel.inventories && vessel.posed->parts.front().kind == part_named("basket"))
            basket = vessel.inventories->front().inventories;
    const auto& carried = *after.character_walkers.front().inventories;
    const auto  saved   = state.save_vessels();
    game_state  restored(seed, false, k_debug_control_modes);
    restored.restore_world(saved, {});
    fmt::print("Tree snapping: {} {:.1f} m high, {} to snap off; holding the hand extractor {} snapped, stopped {}; by hand {} snapped, then moving stopped {}; gathering again {} snapped in all, stopped {}, {} sticks and {} fiber carried, {} and {} in the dropped basket, drawn with its cap {}; after a save round trip {} snapped, trees saved again {}\n",
               tree_species_of(nearest->species).name,
               nearest->height,
               tree_snap_count(*nearest),
               holding,
               holding_stopped,
               before_moving,
               moving_stopped,
               snapped,
               full_stopped,
               count_kind(carried, "wood_stick"),
               count_kind(carried, "plant_fiber"),
               count_kind(basket, "wood_stick"),
               count_kind(basket, "plant_fiber"),
               container_fill_step_of(*find_module<gameplay_container_module>(part_definition(part_named("basket"))), basket) == 0 ? "yes" : "no",
               restored.tree_snapped(nearest->id),
               serial::to_binary(restored.save_vessels().trees) == serial::to_binary(saved.trees) ? "equal" : "differ");
}

// A character with a stone axe beside the same trunk fells it, then cuts up its crown and trunk.
auto run_tree_felling_check(uint64_t seed) -> void {
    const auto site = find_link_surface(seed);
    if (!site)
        return;
    std::optional<tree> nearest;
    const auto          center = tree_cell_of(site->surface);
    for (int64_t z = -4; z <= 4; ++z)
        for (int64_t y = -4; y <= 4; ++y)
            for (int64_t x = -4; x <= 4; ++x)
                for (const auto& value : trees_in_cell(seed, {center.x + x, center.y + y, center.z + z}))
                    if (tree_snap_count(value) && (!nearest || glm::distance(value.base, site->surface) < glm::distance(nearest->base, site->surface)))
                        nearest = value;
    if (!nearest)
        return;
    const glm::dvec3 up{nearest->up};
    const auto       side   = glm::normalize(glm::cross(up, std::abs(up.x) < 0.9 ? glm::dvec3{1, 0, 0} : glm::dvec3{0, 0, 1}));
    const auto       ground = terrain_system::project_to_generated_surface(seed, nearest->base + up * 2.0 + side * (nearest->trunk_radius + 0.7), 0.1, 8);
    if (!ground)
        return;

    auto              p_state = std::make_unique<game_state>(seed, false, k_debug_control_modes);
    vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 2, .next_item = 1};
    scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = *ground + up * 1.0});
    in_one_group_sim(scenario, *ground);
    add_test_players(scenario, 1);
    p_state->restore_world(scenario, {});
    auto       player = p_state->register_player(test_identity(1));
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        p_state->submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(*p_state);
    };
    // A belt holster on a belt carries the axe.
    const inventory_address holster{
        {container_kind::item, 2},
        0
    };
    // Seconds of gathering until the character stops, at most the limit.
    const auto gather_for = [&](extract_target target, int seconds) {
        run(gather_command{.character = 1, .target = target});
        int ticks = 1;
        while (ticks < seconds * 60 && p_state->vessels().character_walkers.front().extract) {
            gameplay_tick(*p_state);
            ++ticks;
        }
        return ticks / 60;
    };
    const auto tree_vessel = [&]() -> std::optional<vessel_state> {
        for (const auto& vessel : p_state->vessels().vessels)
            if (std::ranges::any_of(vessel.layout->parts, [](const structure_part& part) { return find_module<choppable_module>(part_definition(part.kind)) != nullptr; }))
                return vessel;
        return std::nullopt;
    };
    run(spawn_item_command{
        .destination = {{container_kind::character_walker, 1}, 2},
        .kind        = item_named("belt")
    });
    run(spawn_item_command{
        .destination = {{container_kind::item, 1}, 0},
        .kind        = item_named("belt_holster")
    });
    run(spawn_item_command{.destination = holster, .kind = item_named("stone_axe")});
    run(hold_item_command{
        .character = 1,
        .hand      = hand_side::main,
        .item      = held_item{holster, item_named("stone_axe")}
    });
    const auto felling = gather_for(nearest->id, 120);
    for (int tick = 0; tick < 600; ++tick)
        gameplay_tick(*p_state);
    const auto fallen = tree_vessel();
    if (!fallen) {
        fmt::print("Tree felling: no tree vessel\n");
        return;
    }
    const auto  tilt       = glm::degrees(std::acos(std::clamp(glm::dot(glm::dvec3{
                                                                            fallen->rotation * glm::vec3{0, 1, 0}
    },
                                                                        up),
                                                               -1.0,
                                                               1.0)));
    // The character is set down beside the middle of the fallen trunk.
    auto        moved      = p_state->save_vessels();
    const auto& lying_tree = *std::ranges::find(moved.vessels, fallen->id, &saved_vessel::id);
    const auto& trunk_part = *std::ranges::find(lying_tree.layout.parts, structure_part_id{2}, &structure_part::id);
    const auto  middle     = lying_tree.position + glm::dvec3{lying_tree.rotation * (trunk_part.position + glm::vec3{0, trunk_part.parameters.front() / 2, 0})};
    auto        beside     = glm::cross(glm::dvec3{
                                            lying_tree.rotation * glm::vec3{0, 1, 0}
    },
                                        up);
    beside                 = glm::length(beside) > 1e-3 ? glm::normalize(beside) : side;
    const auto stand       = terrain_system::project_to_generated_surface(seed, middle + up * 2.0 + beside * (trunk_part.parameters[1] + 0.7), 0.1, 8);
    if (!stand)
        return;
    moved.character_walkers.front().position = *stand + up * 1.0;
    p_state                                  = std::make_unique<game_state>(seed, false, k_debug_control_modes);
    p_state->restore_world(moved, {});
    player           = p_state->register_player(test_identity(1));
    sequence         = 0;
    const auto crown = gather_for(chopped_part{fallen->id, 3}, 300);
    run(gather_command{
        .character = 1,
        .target    = chopped_part{fallen->id, 2}
    });
    for (int tick = 0; tick < 300; ++tick)
        gameplay_tick(*p_state);
    const auto part_damage = [](const vessel_checkpoint& saved, vessel_id id) {
        const auto& vessel = *std::ranges::find(saved.vessels, id, &saved_vessel::id);
        return std::ranges::find(vessel.layout.parts, structure_part_id{2}, &structure_part::id)->damage;
    };
    const auto saved = p_state->save_vessels();
    game_state restored(seed, false, k_debug_control_modes);
    restored.restore_world(saved, {});
    const auto resaved = restored.save_vessels();
    const auto trunk   = 5 + gather_for(chopped_part{fallen->id, 2}, 300);

    const auto count_kind = [](const std::vector<inventory_instance>& inventories, std::string_view name) {
        uint64_t total = 0;
        for (const auto& inventory : inventories)
            for (const auto& stack : inventory.content)
                total += stack.kind == item_named(name) ? stack.count : 0;
        return total;
    };
    const auto              after = p_state->vessels();
    std::array<uint64_t, 3> lying{};
    size_t                  piles{};
    for (const auto& vessel : after.vessels)
        if (vessel.inventories && vessel.posed->parts.front().kind == part_named("loose_items")) {
            ++piles;
            for (size_t i = 0; const auto* name : {"wood_chunk", "wood_stick", "plant_fiber"})
                lying[i++] += count_kind(vessel.inventories->front().inventories, name);
        }
    const auto& carried = *after.character_walkers.front().inventories;
    fmt::print("Tree felling: {} felled in {} s with a stone axe, felled {}, owned by no faction {}, tilted {:.0f} degrees after 10 s; crown cut up in {} s, trunk in {} s, {} parts left; carried {} chunks, {} sticks, {} fiber; {} piles of {} chunks, {} sticks, {} fiber; after a save round trip felled {}, trunk damage {:.2f} kept {}\n",
               tree_species_of(nearest->species).name,
               felling,
               p_state->tree_felled(nearest->id) ? "yes" : "no",
               fallen->faction == 0 ? "yes" : "no",
               tilt,
               crown,
               trunk,
               tree_vessel() ? tree_vessel()->layout->parts.size() : 0,
               count_kind(carried, "wood_chunk"),
               count_kind(carried, "wood_stick"),
               count_kind(carried, "plant_fiber"),
               piles,
               lying[0],
               lying[1],
               lying[2],
               restored.tree_felled(nearest->id) ? "yes" : "no",
               part_damage(saved, fallen->id),
               part_damage(resaved, fallen->id) == part_damage(saved, fallen->id) ? "yes" : "no");
}

auto run_terrain_gravity_check(uint64_t seed, thread_pool& workers) -> void {
    const auto found = find_link_surface(seed);
    if (!found)
        return;
    const auto [surface, up, along] = *found;
    const auto solid                = [&](glm::dvec3 point) { return terrain_system::generated_signed_distance(seed, point, 0) < 0; };
    const auto side                 = glm::normalize(glm::cross(up, along));
    // Clearance down gravity to generated rock, to the nearest centimetre.
    const auto clearance            = [&](glm::dvec3 point) {
        double distance = 0;
        while (distance < 50 && !solid(point - up * distance))
            distance += 0.01;
        return distance;
    };
    layout_welder rig;
    rig.hull_on_frame();
    const auto turn = view_toward(glm::vec3{along}, glm::vec3{up});

    const auto run = [&](thread_pool* p_workers) {
        game_state        state(seed, false, k_debug_control_modes);
        vessel_checkpoint scenario{.next_vessel = 3, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.vessels.push_back({.id       = 1,
                                    .faction  = test_faction(1),
                                    .position = surface + up * 6.0 - side * 8.0,
                                    .rotation = turn,
                                    .layout   = rig.layout});
        scenario.vessels.push_back({.id = 2, .faction = test_faction(1), .position = surface + up * 3.0 + side * 3.0, .rotation = turn, .layout = crate_layout()});
        scenario.character_walkers.push_back({.id       = 1,
                                              .faction  = test_faction(1),
                                              .player   = 1,
                                              .position = surface + up * 3.0});
        in_one_group_sim(scenario, surface);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        const auto player = state.register_player(test_identity(1));
        for (int tick = 0; tick < 300; ++tick)
            gameplay_tick(state, p_workers);
        const auto rested = state.vessels();
        state.submit_command(player, {
                                         1,
                                         extract_terrain_command{.center = rested.vessels.back().position - up * 1.0, .radius = 1.5}
        });
        for (int tick = 0; tick < 120; ++tick)
            gameplay_tick(state, p_workers);
        double removed = -1;
        for (const auto& result : state.take_command_results(player))
            if (result.extraction)
                removed = result.extraction->estimated_removed_volume_m3;
        return std::tuple{state.hash_state(), rested, state.vessels(), removed};
    };
    const auto [serial_hash, rested, dug, serial_removed]         = run(nullptr);
    const auto [parallel_hash, unused, ignored, parallel_removed] = run(&workers);
    const auto& walker                                            = rested.character_walkers.front();
    const auto& crate                                             = rested.vessels.back();
    const auto& vessel                                            = rested.vessels.front();
    fmt::print("Terrain gravity: {:.2f} m/s2 at a link surface; after 5 s the character is {} {:.2f} m above rock at {:.3f} m/s, the crate {:.2f} m above at {:.3f} m/s, "
               "the vessel {:.3f} m/s; digging {:.3f} m3 under the crate drops it {:.2f} m; serial {:016x}, parallel {:016x} ({})\n",
               glm::length(terrain_system::environment_at(seed, surface).gravity),
               walker.grounded ? "standing" : "NOT standing",
               clearance(walker.position),
               glm::length(walker.linear_velocity),
               clearance(crate.position),
               glm::length(crate.linear_velocity),
               glm::length(vessel.linear_velocity),
               serial_removed,
               glm::dot(crate.position - dug.vessels.back().position, up),
               serial_hash,
               parallel_hash,
               serial_hash == parallel_hash && serial_removed == parallel_removed ? "equal" : "DIFFER");
}

// Dropped items (docs/inventory.md#loose-items) on a link surface. For each grouping, 4 and then 3
// of 8 stones from the backpack, then a small crate put in it holding 2 more, which lies as its part
// with them, and the
// backpack with the rest; then everything is picked up again, in two passes since the pockets fill
// before the backpack is back. Then 700 stones dropped one per item from a cargo crate
// fall into a heap, timed against the ticks before.
auto run_loose_item_check(uint64_t seed, thread_pool& workers) -> void {
    const auto found = find_link_surface(seed);
    if (!found)
        return;
    const auto [surface, up, along] = *found;
    const auto loose_items          = game_content().loose_items;
    const auto small_crate          = part_named("small_crate");
    const auto stone                = item_named("stone");
    const auto set_up               = [&](game_state& state) {
        vessel_checkpoint scenario{.next_vessel = 1, .next_player = 2, .next_character_walker = 2, .next_item = 1};
        scenario.character_walkers.push_back({.id = 1, .faction = test_faction(1), .player = 1, .position = surface + up * 1.0});
        in_one_group_sim(scenario, surface);
        add_test_players(scenario, 1);
        state.restore_world(scenario, {});
        return state.register_player(test_identity(1));
    };
    const auto count_items = [](this const auto& self, const std::vector<inventory_instance>& inventories, item_kind kind) -> uint64_t {
        uint64_t total{};
        for (const auto& inventory : inventories)
            for (const auto& stack : inventory.content)
                total += (stack.kind == kind ? stack.count : 0) + self(stack.inventories, kind);
        return total;
    };
    for (const auto grouping : {loose_item_grouping::pile, loose_item_grouping::stack, loose_item_grouping::item}) {
        game_state state(seed, false, k_debug_control_modes, {}, {}, world_game_rules{.wz_free_construction = true, .loose_items = grouping});
        const auto player = set_up(state);
        uint64_t   sequence{};
        const auto run = [&](game_command command) {
            state.submit_command(player, {++sequence, std::move(command)});
            gameplay_tick(state);
            const auto results = state.take_command_results(player);
            return static_cast<int>(results.empty() ? command_status::count : results.back().status);
        };
        const auto ticks = [&](int count) {
            for (int i = 0; i < count; ++i)
                gameplay_tick(state);
        };
        ticks(120);
        const auto crate_item = *game_content().part_items[small_crate.value];
        run(spawn_item_command{
            .destination = {{container_kind::character_walker, 1}, 0},
            .kind        = item_named("backpack")
        });
        const auto              carried = [&] { return *state.vessels().character_walkers.front().inventories; };
        const inventory_address backpack{
            {container_kind::item, carried().front().content.front().id},
            0
        };
        run(spawn_item_command{.destination = backpack, .kind = stone, .count = 8});
        const auto drop_from_backpack = [&](item_kind kind, uint32_t count) {
            const auto  inventories = carried();
            const auto& content     = inventories.front().content.front().inventories.front().content;
            const auto  stack       = std::ranges::find(content, kind, &item_stack::kind) - content.begin();
            return run(drop_item_command{.character = 1, .source = backpack, .stack = static_cast<uint32_t>(stack), .kind = kind, .count = count});
        };
        struct lying_count {
            size_t   piles{}, crates{};
            uint64_t stones{}, crate_stones{};
            float    edge{};
        };
        const auto lying = [&] {
            lying_count counted;
            for (const auto& vessel : state.vessels().vessels) {
                const auto& part = vessel.layout->parts.front();
                if (vessel.layout->parts.size() != 1)
                    continue;
                if (part.kind == small_crate) {
                    ++counted.crates;
                    if (vessel.inventories && !vessel.inventories->empty())
                        counted.crate_stones += count_items(vessel.inventories->front().inventories, stone);
                }
                if (part.kind != loose_items)
                    continue;
                ++counted.piles;
                counted.edge = std::max(counted.edge, part.parameters.front());
                if (vessel.inventories && !vessel.inventories->empty())
                    counted.stones += count_items(vessel.inventories->front().inventories, stone);
            }
            return counted;
        };
        std::vector<int> v_drops{drop_from_backpack(stone, 4), drop_from_backpack(stone, 3)};
        const auto       stones_dropped = lying();
        run(spawn_item_command{.destination = backpack, .kind = crate_item});
        {
            const auto inventories = carried();
            const auto in_backpack = inventories.front().content.front().inventories.front().content;
            run(spawn_item_command{
                .destination = {{container_kind::item, std::ranges::find(in_backpack, crate_item, &item_stack::kind)->id}, 0},
                .kind        = stone,
                .count       = 2
            });
        }
        v_drops.push_back(drop_from_backpack(crate_item, 1));
        ticks(30);
        v_drops.push_back(run(drop_item_command{
            .character = 1,
            .source    = {{container_kind::character_walker, 1}, 0},
            .stack     = 0,
            .kind      = item_named("backpack"),
            .count     = 1
        }));
        ticks(120);
        const auto       everything = lying();
        std::vector<int> v_picks;
        for (int pass = 0; pass < 2; ++pass) {
            std::vector<vessel_id> v_lying;
            for (const auto& vessel : state.vessels().vessels)
                v_lying.push_back(vessel.id);
            for (const auto id : v_lying)
                if (const auto status = run(pick_up_command{.character = 1, .vessel = id}); !pass)
                    v_picks.push_back(status);
        }
        const auto left = lying();
        fmt::print("Loose items, {}: drops {}; 4 and 3 stones lie as {} objects (largest edge {:.2f} m), with the crate and backpack {} lying items objects holding {} stones and {} small crate parts holding {}; "
                   "first pick-ups {}; left {} objects, held {} stones, {} small crates, backpack on the back {}\n",
                   std::array{"piles", "one per stack", "one per item"}[std::to_underlying(grouping)],
                   v_drops,
                   stones_dropped.piles,
                   stones_dropped.edge,
                   everything.piles,
                   everything.stones,
                   everything.crates,
                   everything.crate_stones,
                   v_picks,
                   state.vessels().vessels.size(),
                   count_items(carried(), stone),
                   count_items(carried(), crate_item),
                   !carried().front().content.empty() && carried().front().content.front().kind == item_named("backpack"));
    }

    game_state state(seed, false, k_debug_control_modes, {}, {}, world_game_rules{.wz_free_construction = true, .loose_items = loose_item_grouping::item});
    const auto player = set_up(state);
    uint64_t   sequence{};
    const auto run = [&](game_command command) {
        state.submit_command(player, {++sequence, std::move(command)});
        gameplay_tick(state, &workers);
        const auto results = state.take_command_results(player);
        return results.empty() ? command_result{.status = command_status::count} : results.back();
    };
    const auto timed = [&](int count) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < count; ++i)
            gameplay_tick(state, &workers);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / count;
    };
    timed(120);
    const auto walker  = state.vessels().character_walkers.front();
    const auto forward = walker.stance * glm::vec3{0, 0, 1};
    const auto crate   = run(spawn_vessel_command{.position = walker.position - glm::dvec3{forward * 1.6f}, .rotation = walker.stance, .part = {.kind = part_named("cargo_crate")}}).vessel;
    run(spawn_item_command{
        .destination = {{container_kind::vessel_part, crate, 1}, 0},
        .kind        = stone,
        .count       = 700
    });
    const auto before  = timed(120);
    const auto dropped = run(drop_item_command{
                                 .character = 1,
                                 .source    = {{container_kind::vessel_part, crate, 1}, 0},
                                 .stack     = 0,
                                 .kind      = stone,
                                 .count     = 700
    })
                             .status;
    const auto falling = timed(60);
    const auto after   = timed(240);
    size_t     count{}, resting{}, buried{};
    double     lowest = std::numeric_limits<double>::max(), highest = std::numeric_limits<double>::lowest();
    for (const auto& vessel : state.vessels().vessels)
        if (vessel.layout->parts.front().kind == loose_items) {
            ++count;
            resting           += glm::length(vessel.linear_velocity) < 0.05f;
            buried            += terrain_system::generated_signed_distance(seed, vessel.position, 0) < 0;
            const auto height  = glm::dot(vessel.position - walker.position, up);
            lowest             = std::min(lowest, height);
            highest            = std::max(highest, height);
        }
    fmt::print("Loose item stress: 700 stones dropped one per item (result {}) lie as {} vessels; {:.2f} ms per tick before, {:.2f} ms while they fall, {:.2f} ms over the next 4 s; {} at rest, "
               "{} with their centre in rock, heap from {:.2f} to {:.2f} m above the character's centre\n",
               static_cast<int>(dropped),
               count,
               before,
               falling,
               after,
               resting,
               buried,
               lowest,
               highest);
}

// Digs around a link surface, bakes part of the edits away, and compares chunks with an unbaked
// world: after the bake, after a save round trip, and on a replica that only received regions.
auto run_terrain_bake_check(uint64_t seed, thread_pool& workers) -> void {
    using namespace terrain_system;
    const auto junctions = generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = generate_links(seed, junctions);
    if (links.links.empty())
        return;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    double      radius = 0;
    while (radius < 40000 && generated_signed_distance(seed, axis + out * radius, 0) < 0)
        radius += 1;
    const auto surface = axis + out * radius;

    std::vector<terrain_edit> edits;
    uint64_t                  state = 0x5eed;
    const auto                next  = [&] {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(state >> 11) * 0x1.0p-53;
    };
    for (int i = 0; i < 60; ++i)
        edits.push_back({
            .operation = next() < 0.8 ? terraform_operation::remove_solid : terraform_operation::add_solid,
            .center    = surface + glm::dvec3{next() - 0.5, next() - 0.5, next() - 0.5}
                   * 24.0,
            .radius    = 0.6 + 2.0 * next()
        });
    world unbaked(seed), baked(seed);
    for (const auto& edit : edits)
        unbaked.terraform_sphere(edit.center, edit.radius, edit.operation);
    for (size_t i = 0; i < 40; ++i)
        baked.terraform_sphere(edits[i].center, edits[i].radius, edits[i].operation);
    const auto start = std::chrono::steady_clock::now();
    size_t     steps = 0;
    while (baked.bake_step(1, 1).empty())
        ++steps;
    const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    world      threaded(seed);
    for (size_t i = 0; i < 40; ++i)
        threaded.terraform_sphere(edits[i].center, edits[i].radius, edits[i].operation);
    {
        task_group jobs;
        while (threaded.bake_step(4, 1, &workers, &jobs).empty())
            std::this_thread::yield();
    }
    const bool wz_threaded_equal = serial::to_binary(threaded.volumes_snapshot()) == serial::to_binary(baked.volumes_snapshot());
    for (size_t i = 40; i < edits.size(); ++i)
        baked.terraform_sphere(edits[i].center, edits[i].radius, edits[i].operation);

    std::vector<chunk_id> chunks;
    for (int lod = 0; lod <= 4; ++lod)
        for (const auto& edit : edits)
            for (const auto id : chunk_ids_in_range(edit.center, lod, 1))
                if (std::ranges::find(chunks, id) == chunks.end())
                    chunks.push_back(id);
    const auto same = [](const chunk& a, const chunk& b) {
        if (a.m_content != b.m_content)
            return false;
        return a.m_content != chunk_content::surface || std::memcmp(&a.m_surface->signed_distance, &b.m_surface->signed_distance, sizeof a.m_surface->signed_distance) == 0;
    };
    // An unbaked chunk may be classified empty or solid from its centre where the baked one holds
    // a lattice of one sign.
    const auto equivalent = [&](const chunk& a, const chunk& b) {
        if (same(a, b))
            return true;
        const auto& lattice  = (a.m_content == chunk_content::surface ? a : b).m_surface->signed_distance.data;
        const bool  wz_empty = (a.m_content == chunk_content::surface ? b : a).m_content == chunk_content::empty;
        for (const auto& plane : lattice)
            for (const auto& row : plane)
                for (const auto value : row)
                    if ((value > 0) != wz_empty)
                        return false;
        return true;
    };
    const auto compare = [&](world& candidate) {
        std::pair<size_t, size_t> counts{};
        for (const auto id : chunks) {
            const auto a = unbaked.get_or_create_chunk(id), b = candidate.get_or_create_chunk(id);
            counts.first  += same(a, b);
            counts.second += equivalent(a, b);
        }
        return counts;
    };
    const auto after_bake = compare(baked);
    const auto volumes    = baked.volumes_snapshot();
    size_t     stored     = 0;
    for (const auto& chunk : volumes.chunks)
        stored += chunk.values.size();
    const auto directory = std::filesystem::temp_directory_path() / fmt::format("retrodrive-bake-check-{}", process_run_id());
    std::filesystem::create_directories(directory);
    const auto read_back = read_terrain_volumes(directory, write_terrain_volumes(directory, volumes));
    std::filesystem::remove_all(directory);
    world      restored(seed);
    const auto regions       = restored.restore(baked.edits_snapshot(), read_back, baked.next_edit_id());
    const auto after_restore = compare(restored);

    world replica(seed, true);
    for (const auto& region : regions)
        replica.apply_authoritative_region(region);
    size_t local = 0, identical = 0;
    for (const auto id : chunks)
        if (replica.can_generate_locally(id)) {
            ++local;
            identical += same(unbaked.get_or_create_chunk(id), replica.get_or_create_chunk(id));
        }
    fmt::print("Terrain bake: 40 of 60 edits baked into {} chunks ({} stored samples, {} boxes) in {} steps, {:.2f} s, {} with runtime jobs; {} left; of {} chunks {} identical and {} equivalent after the bake, {} and {} after a save round trip; "
               "a replica generates {} itself, {} identical, the rest need snapshots\n",
               volumes.chunks.size(),
               stored,
               volumes.boxes.size(),
               steps + 1,
               seconds,
               wz_threaded_equal ? "equal" : "DIFFERENT",
               baked.edit_count(),
               chunks.size(),
               after_bake.first,
               after_bake.second,
               after_restore.first,
               after_restore.second,
               local,
               identical);
}

// Saving an unedited data patch leaves its files as they were, and an override changes only the
// members it names.
auto run_game_data_rewrite_check(const std::vector<std::filesystem::path>& data_directories) -> void {
    const std::string patch{k_root_data_patch};
    const auto        source = std::ranges::find_if(data_directories, [&](const auto& directory) { return std::filesystem::is_directory(directory / patch); });
    if (source == data_directories.end())
        throw std::runtime_error("no data directory holds " + patch);
    const auto copy = std::filesystem::temp_directory_path() / fmt::format("retrodrive-game-data-{}", std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(copy / patch);
    defer remove_copy([&] {
        set_game_data_directories(data_directories);
        std::error_code ignored;
        std::filesystem::remove_all(copy, ignored);
    });
    std::filesystem::copy(*source / patch, copy / patch, std::filesystem::copy_options::recursive);
    set_game_data_directories({copy});
    auto root = read_data_patch(patch);
    write_data_patch(root);
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{file}, {}};
    };
    size_t files{}, unchanged{};
    for (const auto& entry : std::filesystem::directory_iterator(*source / patch)) {
        ++files;
        unchanged += read(entry.path()) == read(copy / patch / entry.path().filename());
    }
    fmt::print("Game data rewrite: {} of {} files unchanged\n", unchanged, files);

    const std::string frame_id{part_definition(part_named("frame")).id};
    const auto        frame_entry            = [&](std::string_view members) { return fmt::format(R"({{"id":"{}"{}}})", frame_id, members); };
    const auto        override_frame_content = [&](std::string json) {
        data_patch check{
            .id       = "override_check",
            .manifest = {.dependencies = {{patch, patch}}}};
        check.catalogs[std::to_underlying(game_data_catalog::parts)].push_back({frame_id, std::move(json)});
        const std::array load_order{root, check};
        return merge_data_patches(load_order);
    };
    const auto override_frame = [&](std::string json) {
        const auto merged = override_frame_content(std::move(json));
        return *std::ranges::find(merged.parts, frame_id, &structure_part_definition::id);
    };
    const auto base               = override_frame(frame_entry(""));
    const auto entry              = frame_entry(R"(,"density":250,"appearance":{"roughness":0.25})");
    auto       expected           = base;
    expected.density              = 250;
    expected.appearance.roughness = 0.25f;
    const auto changed            = override_frame(entry);
    bool       wz_rejected{};
    try {
        override_frame(frame_entry(R"(,"shape":{"pieces":[]})"));
    } catch (const std::runtime_error&) {
        wz_rejected = true;
    }
    const bool wz_merged = serial::to_json(changed) == serial::to_json(expected) && data_patch_entry_of(std::optional{base}, changed).json == entry;
    fmt::print("Data patch override: {}, list length change {}\n", wz_merged ? "merged" : "MISMATCH", wz_rejected ? "rejected" : "ACCEPTED");
    const auto fault = [&](std::string json) -> std::string {
        try {
            compile_game_content(override_frame_content(std::move(json)));
        } catch (const game_data_error& error) {
            return fmt::format("{} at {}", error.record, error.path);
        }
        return "accepted";
    };
    fmt::print("Game data errors: {}; {}; {}\n", fault(frame_entry(R"(,"shape":{"pieces":[]})")), fault(frame_entry(R"(,"engine_hardcoded_referenced":"Changed.")")), fault(frame_entry(R"(,"density":-1)")));

    // A dependency's records are written under the manifest's alias and read back unchanged.
    const auto coal = std::ranges::find(root.catalogs[std::to_underlying(game_data_catalog::items)], std::string_view{"coal"}, [](const data_patch_entry& item) { return serial::from_json<item_definition>(item.json).editor_name; });
    data_patch aliased{
        .id       = "alias_check",
        .manifest = {.dependencies = {{"base", patch}}, .next_record_number = 2}
    };
    auto resource        = serial::from_json<deposit_resource_definition>(root.catalogs[std::to_underlying(game_data_catalog::deposit_resources)].front().json);
    resource.id          = record_id(aliased.id, 1);
    resource.editor_name = "alias_check_resource";
    resource.item.id     = coal->id;
    aliased.catalogs[std::to_underlying(game_data_catalog::deposit_resources)].push_back({resource.id, serial::to_json(resource)});
    aliased.catalogs[std::to_underlying(game_data_catalog::parts)].push_back({frame_id, entry});
    write_data_patch(aliased);
    const auto file_text  = read(aliased.directory / "deposit_resources.json") + read(aliased.directory / "parts.json");
    const auto read_back  = read_data_patch(aliased.id);
    const bool wz_aliased = file_text.contains(fmt::format(R"("item": "base:{}")", *record_number(coal->id))) && file_text.contains(fmt::format(R"("id": "base:{}")", *record_number(frame_id))) && file_text.contains(R"("id": 1)");
    fmt::print("Data patch aliases: {}, read back {}\n", wz_aliased ? "written" : "MISSING", read_back.catalogs == aliased.catalogs ? "equal" : "DIFFERENT");
}

auto print_environment_profile(uint64_t seed) -> void {
    const auto junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto links     = terrain_system::generate_links(seed, junctions);
    if (links.links.empty())
        return;
    const auto& link   = links.links.front();
    const auto  axis   = (link[0] + link[1]) * 0.5;
    const auto  along  = glm::normalize(link[1] - link[0]);
    const auto  out    = glm::normalize(glm::cross(along, std::abs(along.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    double      radius = 0;
    while (radius < 40000 && terrain_system::generated_signed_distance(seed, axis + out * radius, 12) < 0)
        radius += 25;
    std::string line;
    for (const double altitude : {-1000.0, 0.0, 500.0, 1000.0, 2000.0, 3000.0, 4000.0, 5000.0}) {
        const auto reading  = terrain_system::environment_at(seed, axis + out * (radius + altitude));
        const auto toward   = glm::length(reading.gravity) > 0 ? glm::dot(glm::normalize(reading.gravity), -out) : 0.0;
        line               += fmt::format("\n  {:+6.0f} m: gravity {:.2f} m/s2 (axis {:+.2f}), altitude {:+.0f} m, {:.1f} kPa, {:.1f} C, {:.3f} kg/m3", altitude, glm::length(reading.gravity), toward, reading.altitude, reading.pressure / 1000, reading.temperature - 273.15, reading.air_density);
    }
    fmt::print("Environment above link surface at {:.0f} m from its axis:{}\n", radius, line);
}
}

auto run_headless_simulate(const launch_headless_simulate& command, const path_config& paths) -> int {
    activate_game_content(load_game_content(k_vanilla_data_patches));
    // Everything shares a 3 km/s drift so the physics origin must follow. Vessel 1 thrusts and
    // spins with a walker and a crate in its hull section; vessels 2 and 3 collide.
    // The first model prints the reference hash; the others print the same checks under a label.
    const auto run_deck = [&](carry_model model, std::string_view label) {
        game_state      state(0xC0FFEE1234ULL, false, k_debug_control_modes, model);
        const glm::vec3 drift{3000, 0, 0};
        const glm::vec3 spin{0, 0.3f, 0};
        const glm::vec3 deck{1.0f, -1.17f + 0.92f, -2.5f};
        const glm::vec3 crate_deck{-0.8f, -1.17f + 0.4f + 0.02f, -2.5f};
        layout_welder   welder;
        welder.weld(place_on_surface({
                                         .part        = 1,
                                         .point       = {0, 0, -1},
                                         .normal      = {0, 0, -1},
                                         .face_center = {0, 0, -1}
        },
                                     {.kind = part_named("hull_section")},
                                     true));
        welder.weld({
            .kind     = part_named("main_engine"),
            .position = {0, 0, 1.55f}
        });
        const auto&       thruster = welder.layout;
        vessel_checkpoint scenario{.next_vessel = 5, .next_player = 5, .next_character_walker = 2, .next_item = 2};
        scenario.vessels.push_back({.id               = 1,
                                    .faction          = test_faction(1),
                                    .linear_velocity  = drift,
                                    .angular_velocity = spin,
                                    .layout           = thruster,
                                    .commands         = {.throttle = 1}});
        scenario.vessels.push_back({
            .id               = 2,
            .faction          = test_faction(3),
            .position         = {-2, 0,    30},
            .linear_velocity  = drift + glm::vec3{2,  0,    0 },
            .angular_velocity = {0,  0.5f, 0 },
            .layout           = frame_layout()
        });
        scenario.vessels.push_back({
            .id               = 3,
            .faction          = test_faction(4),
            .position         = {6, 0,    30},
            .linear_velocity  = drift - glm::vec3{2, 0,    0 },
            .angular_velocity = {0, 1.0f, 0 },
            .layout           = frame_layout()
        });
        scenario.character_walkers.push_back({.id              = 1,
                                              .faction         = test_faction(2),
                                              .player          = 2,
                                              .position        = glm::dvec3{deck},
                                              .linear_velocity = drift + glm::cross(spin, deck)});
        auto backpack = new_item_stack(item_named("backpack"), 1, 1);
        backpack.inventories[0].content.push_back(new_item_stack(item_named("ration_pack"), 1));
        scenario.vessels.push_back({.id               = 4,
                                    .faction          = test_faction(2),
                                    .position         = glm::dvec3{crate_deck},
                                    .linear_velocity  = drift + glm::cross(spin, crate_deck),
                                    .angular_velocity = spin,
                                    .layout           = crate_layout(),
                                    .inventories      = {{.part = 1, .inventories = {{.content = {std::move(backpack), new_item_stack(item_named("flour_sack"), 1), new_item_stack(item_named("ration_pack"), 6)}}}}}});
        in_one_group_sim(scenario);
        add_test_players(scenario, 4);
        state.restore_world(scenario, {});
        state.register_player(test_identity(1));
        const auto walker        = state.register_player(test_identity(2));
        const auto deck_position = [&] {
            const auto snapshot = state.vessels();
            return snapshot.character_walkers.front().carrier ? snapshot.character_walkers.front().carrier_position : glm::vec3{NAN};
        };
        // The crate's place in the frame of the vessel carrying it.
        const auto crate_on_deck = [](const vessel_snapshot& snapshot) {
            const auto crate   = std::ranges::find(snapshot.vessels, vessel_id{4}, &vessel_state::id);
            const auto carrier = std::ranges::find(snapshot.vessels, crate->carrier, &vessel_state::id);
            return carrier != snapshot.vessels.end() ? glm::conjugate(carrier->rotation) * glm::vec3{crate->position - carrier->position} : glm::vec3{NAN};
        };
        const auto              crate_position = [&] { return crate_on_deck(state.vessels()); };
        // The walker puts on the backpack, fills it, then tries a sack too big for it.
        const inventory_address hold{
            {container_kind::vessel_part, 4, 1},
            0
        },
            back{{container_kind::character_walker, 1}, 0}, backpack_main{{container_kind::item, 1}, 0};
        const std::array<move_item_command, 3> moves{
            move_item_command{.character = 1, .source = hold, .stack = 0, .kind = item_named("backpack"),    .count = 1, .destination = back         },
            move_item_command{.character = 1, .source = hold, .stack = 1, .kind = item_named("ration_pack"), .count = 4, .destination = backpack_main},
            move_item_command{.character = 1, .source = hold, .stack = 0, .kind = item_named("flour_sack"),  .count = 1, .destination = backpack_main},
        };
        std::vector<command_status> move_results;
        uint64_t                    walker_sequence{};
        glm::vec3                   settled{NAN}, crate_settled{NAN};
        for (uint64_t tick = 0; tick < command.ticks; ++tick) {
            if (tick >= 30 && tick < 30 + moves.size())
                state.submit_command(walker, {++walker_sequence, moves[tick - 30]});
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
        fmt::print("{}Headless simulation: {} ticks, state hash {:016x}, vessel 1 at {:.1f} m/s, walker carried by {} drifted {:.4f} m on deck, crate carried by {} drifted {:.4f} m, origin moving {:.1f} m/s in {} simulation groups, "
                   "{}-cell chunks, build {}\n",
                   label,
                   state.tick_game_head(),
                   state.hash_state(),
                   glm::length(snapshot.vessels.front().linear_velocity),
                   snapshot.character_walkers.front().carrier,
                   glm::length(deck_position() - settled),
                   std::ranges::find(snapshot.vessels, vessel_id{4}, &vessel_state::id)->carrier,
                   glm::length(crate_position() - crate_settled),
                   glm::length(snapshot.groups_sim_physics.front().origin_velocity),
                   snapshot.groups_sim_tick.size(),
                   terrain_system::k_chunk_size_in_cells,
                   build_identity::id);
        const auto  mass_of        = [](float base, const auto& actor) { return base + inventories_mass(*actor.inventories); };
        const auto  crate_contents = [](const vessel_snapshot& from) { return std::ranges::find(from.vessels, vessel_id{4}, &vessel_state::id)->inventories->front().inventories; };
        std::string results;
        for (const auto status : move_results)
            results += fmt::format("{}{}", results.empty() ? "" : ", ", static_cast<int>(status));
        fmt::print("{}Inventory: walker {:.1f} kg, crate {:.1f} kg, move results {} (applied {}, full {})\n", label, mass_of(actor_definition_of(container_kind::character_walker).mass, snapshot.character_walkers.front()), part_mass(crate_layout().parts.front()) + inventories_mass(crate_contents(snapshot)), results, static_cast<int>(command_status::applied), static_cast<int>(command_status::container_full));
        game_state restored(0xC0FFEE1234ULL, false, k_debug_control_modes, model);
        restored.restore_world(serial::from_tagged_binary<vessel_checkpoint>(serial::to_tagged_binary(state.save_vessels())), {});
        const auto before = state.vessels().character_walkers.front();
        gameplay_tick(state);
        gameplay_tick(restored);
        const auto expected = state.vessels().character_walkers.front(), actual = restored.vessels().character_walkers.front();
        fmt::print("{}Save round trip: walker carried by {}, deck offset {:.6f} m from the unsaved run, moved {:.6f} m on deck in one tick\n", label, actual.carrier, glm::length(actual.carrier_position - expected.carrier_position), glm::length(expected.carrier_position - before.carrier_position));
        const auto expected_crate = state.vessels(), actual_crate = restored.vessels();
        const auto same = [](const auto& a, const auto& b) { return serial::to_binary(a) == serial::to_binary(b); };
        fmt::print("{}Save round trip: crate carried by {}, deck offset {:.6f} m from the unsaved run, inventories {}\n",
                   label,
                   std::ranges::find(actual_crate.vessels, vessel_id{4}, &vessel_state::id)->carrier,
                   glm::length(crate_on_deck(actual_crate) - crate_on_deck(expected_crate)),
                   same(*actual.inventories, *expected.inventories) && same(crate_contents(actual_crate), crate_contents(expected_crate)) ? "equal" : "differ");
    };
    run_deck(carry_model::deferred_reaction, "");
    run_deck(carry_model::resting_reaction, "[resting reaction] ");
    print_environment_profile(0xC0FFEE1234ULL);
    run_orientation_check();
    run_airship_check(0xC0FFEE1234ULL);
    run_helm_check(0xC0FFEE1234ULL);
    run_buoyancy_check(0xC0FFEE1234ULL);
    run_drag_check(0xC0FFEE1234ULL);
    run_control_surface_check(0xC0FFEE1234ULL);
    run_storage_check(0xC0FFEE1234ULL);
    run_damage_check(0xC0FFEE1234ULL);
    run_crafting_check(0xC0FFEE1234ULL);
    run_holding_check(0xC0FFEE1234ULL);
    run_construction_check(0xC0FFEE1234ULL);
    run_mixture_check(0xC0FFEE1234ULL);
    run_corridor_check();
    run_hinge_check();
    run_hinge_seat_check();
    run_shaft_drive_check();
    run_crafting_machine_check();
    run_windmill_check(0xC0FFEE1234ULL);
    run_shaft_propeller_check(0xC0FFEE1234ULL);
    run_shaft_wear_check();
    run_fit_check();
    run_compartment_check();
    run_start_check();
    run_foundation_check(0xC0FFEE1234ULL);
    run_attach_check(0xC0FFEE1234ULL);
    run_character_action_state_check();
    run_faction_check(0xC0FFEE1234ULL);
    run_character_building_check(0xC0FFEE1234ULL);
    run_connection_check(0xC0FFEE1234ULL);
    run_biome_check(0xC0FFEE1234ULL);
    run_tree_check(0xC0FFEE1234ULL);
    run_deposit_check(0xC0FFEE1234ULL);
    run_tree_snapping_check(0xC0FFEE1234ULL);
    run_tree_felling_check(0xC0FFEE1234ULL);
    run_game_data_rewrite_check(paths.data);
    run_carry_check(carry_model::deferred_reaction, "deferred reaction");
    run_carry_check(carry_model::resting_reaction, "resting reaction");
    thread_pool workers;
    run_terrain_bake_check(0xC0FFEE1234ULL, workers);
    run_group_sim_check(workers);
    run_host_status_check(0xC0FFEE1234ULL, workers);
    run_chat_check(0xC0FFEE1234ULL, workers);
    run_script_check(workers, paths.data);
    run_terrain_gravity_check(0xC0FFEE1234ULL, workers);
    run_loose_item_check(0xC0FFEE1234ULL, workers);
    return 0;
}
