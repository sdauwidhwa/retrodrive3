#pragma once

#include "gameplay/carry_model.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/tree.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "gameplay/world_game_rules.hpp"
#include "physics/physics_world.hpp"
#include "runtime/build_compatibility.hpp"
#include <array>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <tuple>

// Server simulation, or a world replica with command execution and identity allocation disabled.
// Presentation reads the replica; only the connection may import authoritative region/chunk data.
struct game_state {
    explicit game_state(uint64_t seed = 0, bool replica = false, player_game_control_mode_allowed allowed = {}, carry_model carry = {}, world_engine_settings engine = {}, world_game_rules rules = {})
        : allowed_control_modes(allowed)
        , carry(carry)
        , engine(engine)
        , rules(rules)
        , m_terrain_world(seed, replica)
        , m_replica(replica) {
        terrain_loading.attach_jobs(m_session_jobs);
        if (!replica) {
            m_npc_factions = generate_npc_factions(seed);
            publish_factions();
        }
    }
    ~game_state() { close(); }
    const player_game_control_mode_allowed allowed_control_modes;
    const carry_model                      carry;
    const world_engine_settings            engine;
    const world_game_rules                 rules;
    auto                                   attach_client_jobs(task_group& jobs) -> void { jobs.attach_to(m_session_jobs); }

    // A new identity founds its own faction; a known one gets its player back.
    auto               register_player(const player_identity& identity, std::string_view build = build_identity::id) -> player_id;
    auto               disconnect_player(player_id player) -> void;
    auto               submit_command(player_id authenticated_player, command_request request) -> command_receipt;
    auto               take_command_results(player_id player) -> std::vector<command_result>;
    [[nodiscard]] auto tick_game_head() const -> uint64_t;
    // Deterministic digest of authoritative simulation state, for lockstep and sprint comparisons.
    [[nodiscard]] auto hash_state() const -> uint64_t;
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

    // Finite deposits something was taken from, changed after the given revision.
    auto deposits_since(uint64_t revision) const -> std::vector<deposit_state>;
    auto apply_server_deposits(std::span<const deposit_state> changed) -> void;
    auto deposit_taken(deposit_id id) const -> uint32_t;
    // Trees something was snapped off, changed after the given revision.
    auto trees_since(uint64_t revision) const -> std::vector<tree_state>;
    auto apply_server_trees(std::span<const tree_state> changed) -> void;
    auto tree_snapped(tree_id id) const -> uint32_t;
    auto find_tree(tree_id id) const -> std::optional<tree>;
    auto tree_felled(tree_id id) const -> bool;
    // Replaced whole when a tree is felled, so readers keep what they hold.
    auto felled_trees() const -> std::shared_ptr<const std::set<tree_id>>;
    // The authority's current roster, or the replica's last received one.
    auto factions() const -> faction_roster;
    auto apply_server_factions(faction_roster value) -> void;
    // Generated on first use.
    auto faction_monoliths() const -> const std::vector<faction_monolith>&;
    auto world_spawn() const -> glm::dvec3;
    // Generated on first use and kept; safe from any thread.
    auto trees_in_cell(tree_cell_id cell) const -> std::shared_ptr<const std::vector<tree>>;
    auto save_vessels() const -> vessel_checkpoint;
    // A next_edit_id of zero follows the last edit.
    auto restore_world(const vessel_checkpoint& saved, std::span<const terrain_system::terrain_edit> edits, terrain_system::terrain_volumes volumes = {}, terrain_system::terrain_edit_id next_edit_id = 0) -> void;
    auto vessels() const -> vessel_snapshot;
    auto apply_server_vessels(vessel_snapshot value) -> bool;
    auto sample_vessels(double server_time) const -> std::vector<vessel_state>;
    // vessels must be the result of sample_vessels for the same time.
    auto sample_character_walkers(double server_time, std::span<const vessel_state> vessels) const -> std::vector<character_walker_state>;

private:
    friend auto gameplay_tick(game_state&, thread_pool*) -> void;
    friend auto update_terrain_loading(game_state&, thread_pool&) -> void;
    auto        apply_tick_commands(thread_pool* p_workers) -> bool;
    auto        apply_vessel_command(player_id player, const game_command& command, command_result& result) -> void;
    auto        apply_character_walker_command(player_id player, const game_command& command, command_result& result) -> void;
    auto        apply_inventory_command(player_id player, const game_command& command, command_result& result) -> void;
    auto        apply_loose_item_command(player_id player, const game_command& command, command_result& result) -> void;
    auto        apply_faction_command(player_id player, const game_command& command, command_result& result) -> void;
    // A container at the top of its nesting, a character or a vessel part with storage, with a draft
    // of its inventories that a command commits once it succeeds.
    struct group_sim_physics;
    struct material_source {
        container_ref                         ref;
        group_sim_physics*                    p_physics{};
        glm::dvec3                            position{}; // World centre, for reach.
        std::span<const inventory_definition> owners;
        std::vector<inventory_instance>       draft;
        bool                                  wz_touched{};
    };
    auto        find_material_source(container_ref ref) -> std::optional<material_source>;
    // The source at the top of the nesting holding the address.
    auto        find_address_source(const inventory_address& address) -> std::optional<material_source>;
    // The character itself, or a source in its group within its inventory reach.
    static auto wz_within_inventory_reach(character_walker_id character, const group_sim_physics& physics, glm::dvec3 position, const material_source& source) -> bool;
    // The character, then parts with storage within its inventory reach, by vessel and part
    // (docs/crafting.md#recipes).
    auto        material_sources(character_walker_id character) -> std::vector<material_source>;
    // An extracted unit: into the character, else storage within its reach, where loose items take it
    // only into the container items lying among them.
    auto        deliver_extracted(character_walker_id character, const item_stack& unit) -> bool;
    // Loose items vessels it empties are removed and the rest resized.
    auto        commit_material_source(material_source& source) -> void;
    // Take from the sources in order; false, with the drafts partly changed, if they hold too few.
    static auto take_materials(std::vector<material_source>& sources, const recipe_stack& input, double scale, std::vector<item_stack>& taken) -> bool;
    // Into the first source that admits the stack.
    static auto deliver_materials(std::vector<material_source>& sources, const item_stack& stack) -> bool;
    // A recipe output: plain items as one stack, container items one at a time with new IDs.
    auto        deliver_output(std::vector<material_source>& sources, const item_stack& made) -> bool;
    // The player's character nearest the site within its build reach.
    auto        builder_near(player_id player, glm::dvec3 site) -> std::optional<character_walker_id>;
    // Whether the player may build at the site: one of its characters within build reach, unless the
    // debug free camera is allowed.
    auto        builder_status(player_id player, glm::dvec3 site) -> command_status;
    // Takes what building the part takes from the sources (docs/construction.md#building-from-materials);
    // a stored part brings what it holds into contents. Sets what the part is made of.
    auto        take_construction_materials(std::vector<material_source>& sources, structure_part& part, std::vector<inventory_instance>& contents) -> command_status;
    // Unless construction is free, the player's builder near the site pays for the part.
    auto        take_building_materials(player_id player, structure_part& part, glm::dvec3 site, std::vector<inventory_instance>& contents) -> command_status;
    auto        faction_of_player(player_id player) const -> faction_id;
    // Callers of the rest hold m_command_mutex.
    auto        wz_faction_attended(faction_id faction) const -> bool;
    auto        found_player_faction(player_id player) -> faction_id;
    auto        remove_abandoned_factions() -> void;
    auto        publish_factions() -> void;
    // Hand extraction, snapping off trees and core drills, once per tick between commands and stepping.
    auto        extract_deposits() -> void;
    auto        bake_terrain(uint64_t tick, thread_pool* p_workers) -> void;
    auto        cached_deposit(deposit_id id) -> const std::optional<deposit>&;
    auto        take_from_deposit(deposit_id id) -> void;
    auto        snap_from_tree(tree_id id) -> void;
    // Callers hold m_command_mutex.
    auto        publish_felled_trees() -> void;
    // Records the tree felled and puts its structure, anchored by its root and owned by no faction,
    // in its place; the root to cut it through, or nothing at the vessel limit.
    auto        fell_tree(group_sim_physics& physics, const tree& value) -> std::optional<chopped_part>;
    // One axe stroke on the part; false once it is destroyed, its items given to the character, then
    // storage within its reach, then laid in piles where it was.
    auto        chop_part(group_sim_physics& physics, character_walker_id character, const chopped_part& target, const chopping_module& axe) -> bool;
    // A part the axe can cut up from the point.
    auto        part_within(const group_sim_physics& physics, const chopped_part& target, glm::dvec3 point, double reach) const -> bool;
    auto        remove_vessel_part(group_sim_physics& physics, vessel_id vessel, structure_part_id part) -> void;
    // The step's hits damage the parts they struck (docs/roadmap.md#damage); once per tick after
    // stepping, so new vessels take identities in a fixed order.
    auto        damage_from_impacts() -> void;
    // Turns every transmission one tick (docs/simulation.md#shafts-and-wheels-plan).
    auto        step_shafts(group_sim_physics& physics) -> void;
    // Runs the recipes of crafting machines whose work is done, once per tick after stepping, so new
    // container items take identities in a fixed order.
    auto        finish_machine_recipes() -> void;
    // The step's shaft wear, once per tick after stepping; at 1 a shaft is removed, a part destroyed.
    auto        apply_shaft_wear() -> void;
    auto        damage_vessel_connection(group_sim_physics& physics, vessel_id vessel, structure_socket socket, float added) -> void;
    // Destroys the part once its damage reaches 1.
    auto        damage_vessel_part(group_sim_physics& physics, vessel_id vessel, structure_part_id part, float added) -> void;
    // Removes the part with its connections and spills what it stored as loose items. Parts held on
    // only through it come loose as vessels of their own, or at the vessel limit are destroyed too.
    auto        destroy_vessel_part(group_sim_physics& physics, vessel_id vessel, structure_part_id part) -> void;
    // A damaged part a hammer reaches from the point.
    static auto wz_repairable(const group_sim_physics& physics, const repaired_part& target, glm::dvec3 point, double reach) -> bool;
    // One hammer stroke; false once no damage is left.
    static auto repair_part(group_sim_physics& physics, const repaired_part& target, const repairing_module& hammer) -> bool;
    // In loose items piles at the point, stacked upward clear of what lies there; what the vessel
    // limit leaves no room for is lost.
    auto        lay_loose_items(group_sim_physics& physics, faction_id faction, glm::dvec3 at, glm::quat rotation, std::vector<item_stack> stacks) -> void;
    auto        publish_vessels() -> void;
    // What carries an actor: a compartment of a vessel's part, or the seat the actor mans
    // outside any compartment (docs/simulation.md#carry). No vessel means free.
    struct actor_carrier {
        vessel_id                 vessel{};
        structure_part_id         part{};
        uint16_t                  compartment{}; // Into the part's compartments, or k_seat.
        static constexpr uint16_t k_seat                                  = UINT16_MAX;
        auto                      operator<=>(const actor_carrier&) const = default;
    };
    struct simulated_vessel {
        faction_id                                  faction{};      // Zero for none: nobody builds on it.
        handle_rigid_body                           body;           // Body 0, the heaviest.
        std::vector<handle_rigid_body>              v_other_bodies; // Bodies 1 onward.
        std::vector<handle_hinge>                   v_hinges;       // One per turning hinge, in turning_hinges order.
        std::shared_ptr<const structure_layout>     layout;
        structure_body_map                          bodies;
        std::shared_ptr<const structure_layout>     posed;                // The layout as it stands in body 0's frame; see refresh_posed_layout.
        std::map<structure_part_id, float>          hinge_targets;        // Degrees, by turning hinge.
        vessel_commands                             commands;
        float                                       gas_temperature{};    // See vessel_state.
        actor_carrier                               carrier;
        float                                       support_debt{};       // See apply_carry.
        glm::vec3                                   known_force{};        // On every body, world space, this tick.
        std::vector<glm::vec3>                      v_known_torques;      // By body, world space, this tick.
        glm::vec3                                   terrain_gravity{};    // Passed to carried actors this tick; see apply_terrain_gravity.
        std::map<structure_part_id, uint64_t>       drill_progress;       // Ticks toward the next unit, by core drill.
        vessel_shafts                               shafts;
        std::map<structure_part_id, float>          crank_efforts;        // This tick's, -1..1, by hand crank.
        std::shared_ptr<const structure_layout>     transmissions_layout; // The layout transmissions were found in.
        std::vector<shaft_transmission>             v_transmissions;
        std::vector<crafting_machine_state>         crafting_machines;    // See vessel_state.
        std::vector<excavator_state>                excavators;           // See vessel_state.
        bool                                        wz_on_ground{};       // Body 0 touches something static this tick.
        bool                                        wz_parked{};          // On the ground, asleep or carried: the wind does not push it.
        std::map<structure_part_id, float>          part_wear;            // Added by overloaded shaft parts this tick, applied after the step.
        std::map<structure_socket, float>           connection_wear;      // Likewise by shafts, by either end.
        // Replaced whole on change, so snapshots share it; null while nothing is stored.
        std::shared_ptr<const vessel_contents_list> inventories;
        uint32_t                                    inventory_revision{};
        auto                                        body_handle(uint32_t index) const -> handle_rigid_body { return index ? v_other_bodies.at(index - 1) : body; }
    };
    // Creates the bodies, hinges and collision filter of a vessel whose layout is set; others
    // holds bodies 1 onward.
    static auto build_vessel_bodies(physics_world& world, simulated_vessel& vessel, const vessel_body_state& first, std::span<const vessel_body_state> others) -> void;
    // Moves a vessel to a new layout. Each body takes the pose and motion of the old body its first
    // remaining segment was in, or of the fallback body when it has none.
    // The new layout's origin lies at offset in the old one's coordinates.
    static auto relayout_vessel(physics_world& world, simulated_vessel& vessel, std::shared_ptr<const structure_layout> layout, uint32_t fallback_body, glm::vec3 offset) -> void;
    static auto link_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void;
    // What a body weighs beyond its parts: its cables and what its parts store.
    static auto body_added_mass(const simulated_vessel& vessel, uint32_t body) -> float;
    // A dynamic body's mass, or zero for a static one.
    static auto vessel_body_mass(const simulated_vessel& vessel, uint32_t body) -> float;
    // Replaces what a part stores and updates its body's mass.
    static auto store_part_inventories(physics_world& world, simulated_vessel& vessel, structure_part_id part, std::vector<inventory_instance> inventories) -> void;
    static auto unlink_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void;
    static auto destroy_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void;
    static auto refresh_posed_layout(const physics_world& world, simulated_vessel& vessel) -> void;
    // A one-part vessel lying free, as dropped items do; contents go to its part.
    auto        spawn_loose_vessel(group_sim_physics& physics, faction_id faction, const structure_part& part, glm::dvec3 position, glm::quat rotation, glm::vec3 velocity, std::vector<inventory_instance> contents) -> vessel_id;
    // A loose items vessel is removed once empty and otherwise sized to what it holds.
    static auto settle_loose_items(group_sim_physics& physics, vessel_id id) -> void;
    static auto body_poses(const physics_world& world, const simulated_vessel& vessel) -> std::vector<structure_body_pose>;
    struct simulated_character_walker {
        faction_id                                             faction{};
        player_id                                              player{}; // 0 for a faction character.
        handle_rigid_body                                      body;
        actor_carrier                                          carrier;
        float                                                  support_debt{};
        glm::quat                                              look{1, 0, 0, 0};   // In the carrier body's frame, or the world's while free.
        glm::quat                                              stance{1, 0, 0, 0}; // World rotation of the body.
        uint32_t                                               reference_epoch{};
        glm::vec3                                              move{};
        uint64_t                                               control_until{};
        bool                                                   grounded{};
        handle_rigid_body                                      ground{}; // What the walker stands on this tick.
        glm::vec3                                              thrust{}; // EVA backpack force this tick, world space.
        vessel_id                                              seat_vessel{};
        structure_part_id                                      seat_part{};
        uint16_t                                               seat_index{}; // Into the part's seats.
        seat_input_values                                      seat_inputs;
        // Replaced whole on change, so snapshots share it.
        std::shared_ptr<const std::vector<inventory_instance>> inventories;
        uint32_t                                               inventory_revision{1};
        std::optional<extract_target>                          extract;
        uint64_t                                               extract_progress{};
        float                                                  extract_fraction{}; // Published; follows extract_progress.
        std::optional<held_item>                               held_main_hand, held_off_hand;
        std::vector<character_action_state_entry>              action_states;
        character_action_behaviour_set                         action_behaviours{}; // Of action_states.
    };
    static auto settle_held_items(character_walker_id id, simulated_character_walker& walker) -> void;
    // Seats are manned, and carry their characters, only while an action state operates them.
    static auto wz_operating_seat(const simulated_character_walker& walker) -> bool { return (walker.action_behaviours & character_action_behaviour_bit<action_behaviour_operate_seat>()) != 0; }
    struct chunk_order {
        auto operator()(const terrain_system::chunk_id& a, const terrain_system::chunk_id& b) const -> bool {
            return std::tie(a.lod, a.z, a.y, a.x) < std::tie(b.lod, b.z, b.y, b.x);
        }
    };
    struct tree_collider {
        handle_static_collision handle;
        bool                    wz_built{};
        uint64_t                needed_until{}; // Exclusive tick_game.
    };
    struct terrain_collider {
        handle_static_collision handle; // Invalid for a chunk without surface.
        bool                    wz_built{};
        uint64_t                content{};
        uint64_t                needed_until{}; // Exclusive tick_game.
    };
    // content hashes the lattice: a bake changes revisions but not the terrain, and must not
    // reinstall colliders at whatever tick its runtime jobs finish.
    struct terrain_shape {
        uint64_t                  revision{};
        uint64_t                  content{};
        JPH::RefConst<JPH::Shape> shape;
        uint64_t                  used{};
    };
    struct group_sim_physics {
        group_sim_physics_id                                              id{};
        std::unique_ptr<physics_world>                                    world; // Created on first use.
        std::map<vessel_id, simulated_vessel>                             vessels;
        std::map<character_walker_id, simulated_character_walker>         character_walkers;
        // LOD0 terrain near the actors. A static collider cannot follow a moving frame, so the frame
        // rests while any exist.
        std::map<terrain_system::chunk_id, terrain_collider, chunk_order> terrain_colliders;
        std::map<faction_id, handle_static_collision>                     monolith_colliders; // Near the actors, like terrain colliders.
        std::map<tree_id, tree_collider>                                  tree_colliders;     // Near the actors, like terrain colliders.
        std::pair<uint64_t, uint64_t>                                     terrain_revisions;  // Edit and volumes revisions last checked.

        auto wz_empty() const -> bool { return vessels.empty() && character_walkers.empty(); }
        // The frame rests while any static collider or building body exists.
        auto wz_static_colliders() const -> bool {
            return !terrain_colliders.empty() || !monolith_colliders.empty() || !tree_colliders.empty() || std::ranges::any_of(vessels, [](const auto& item) { return std::ranges::contains(item.second.bodies.v_fixed, true); });
        }
    };
    // Holds exactly one group_sim_physics, with the same ID.
    struct group_sim_tick {
        group_sim_tick_id              id{};
        uint64_t                       tick{};
        std::vector<group_sim_physics> v_group_sim_physics;
    };
    struct located_vessel {
        group_sim_physics* p_physics{};
        simulated_vessel*  p_vessel{};
    };
    struct located_character_walker {
        group_sim_physics*          p_physics{};
        simulated_character_walker* p_walker{};
    };
    // An actor as grouping sees it: a bounding sphere, its velocity, and the vessels it must stay
    // with (its carrier and the vessel whose seat it mans).
    struct group_sim_member {
        uint64_t                key{};
        glm::dvec3              position{}, velocity{};
        double                  radius{};
        std::array<uint64_t, 2> v_bound_to{};
    };
    auto request_world(group_sim_physics& physics) -> physics_world&;
    auto find_vessel(vessel_id id) -> located_vessel;
    auto find_character_walker(character_walker_id id) -> located_character_walker;
    auto vessel_count() const -> size_t;
    auto character_walker_count() const -> size_t;
    auto find_group_sim(group_sim_tick_id id) -> group_sim_physics*;
    auto create_group_sim(glm::dvec3 origin, glm::dvec3 origin_velocity) -> group_sim_physics&;
    // The group a new actor at position joins: every group within merging distance merged into one,
    // or a new group there.
    auto group_sim_for(glm::dvec3 position, double radius, glm::dvec3 velocity) -> group_sim_physics&;
    auto group_sim_members(const group_sim_physics& physics) const -> std::vector<group_sim_member>;
    auto merge_groups_sim() -> void;
    auto split_groups_sim() -> void;
    // Moves the actors with these keys, into another group's world. Takes
    // IDs because creating a group may move the others.
    auto move_to_group_sim(group_sim_tick_id from, group_sim_tick_id to, std::span<const uint64_t> keys) -> void;
    auto erase_empty_groups_sim() -> void;
    auto step_groups_sim(thread_pool* p_workers) -> void;
    auto tick_game_physics(group_sim_tick& tick_group, group_sim_physics& physics) -> void;
    // This tick's forces on a vessel's bodies, in world space by body, before they reach Jolt.
    struct vessel_force_sum {
        std::vector<glm::vec3> v_forces;
        std::vector<uint8_t>   v_pushed;
    };
    // Force and point in the body's layout coordinates; also adds to the vessel's known forces.
    static auto push_vessel_force(const physics_world& world, simulated_vessel& vessel, vessel_force_sum& sum, uint32_t body, glm::vec3 force, glm::vec3 point) -> void;
    // Drag, control surfaces and buoyancy; see docs/flight.md#drag, #control-surfaces and #buoyancy.
    auto        apply_air_forces(group_sim_physics& physics, vessel_id id, simulated_vessel& vessel, vessel_force_sum& sum) -> void;
    // Thrust of the shaft propellers at the speeds the last step left.
    static auto refresh_transmissions(simulated_vessel& vessel) -> void;
    auto        push_shaft_propellers(const group_sim_physics& physics, simulated_vessel& vessel, vessel_force_sum& sum) const -> void;
    auto        update_parked(const group_sim_physics& physics, simulated_vessel& vessel) const -> void;
    // How fast a propeller moves along its thrust through the air, wind included.
    struct propeller_airflow {
        glm::quat head{1, 0, 0, 0};
        float     advance{}; // Speed of the rotor through the air along its thrust.
    };
    auto propeller_airflow_of(const physics_world& world, const simulated_vessel& vessel, const structure_part& part, const shaft_propeller_module& propeller) const -> propeller_airflow;
    // Delivers what the excavators dug and picks what they dig until the next tick.
    auto run_excavators(group_sim_physics& physics, simulated_vessel& vessel) -> void;
    // Air density at body 0 over sea level's.
    auto relative_air_density(const group_sim_physics& physics, const simulated_vessel& vessel) const -> float;
    auto follow_physics_origin(group_sim_physics& physics) -> void;
    auto update_terrain_colliders(group_sim_physics& physics, uint64_t tick) -> void;
    auto update_monolith_colliders(group_sim_physics& physics, std::span<const group_sim_member> members) -> void;
    auto update_tree_colliders(group_sim_physics& physics, std::span<const group_sim_member> members, uint64_t tick) -> void;
    // Shared by every group; built from the authority's chunk when its revision changes.
    auto terrain_collider_shape(terrain_system::chunk_id id, uint64_t tick) -> const terrain_shape;
    auto evict_terrain_shapes(uint64_t tick) -> void;
    auto update_carriers(group_sim_physics& physics) -> void;
    struct placed_compartment {
        actor_carrier carrier;
        glm::dvec3    center{};
        glm::quat     rotation{1, 0, 0, 0};
        glm::vec3     half_extents{};
        float         volume{};
        auto          contains(const glm::dvec3& point, float margin) const -> bool {
            const auto local = glm::conjugate(rotation) * glm::vec3{point - center};
            return glm::all(glm::lessThanEqual(glm::abs(local), half_extents + margin));
        }
    };
    static auto placed_compartments(const group_sim_physics& physics) -> std::vector<placed_compartment>;
    auto        carrier_at(const group_sim_physics& physics, const glm::dvec3& point) const -> actor_carrier;
    struct carrier_reading {
        handle_rigid_body body;
        uint32_t          index{};   // Of the body in its vessel.
        glm::vec3         gravity{}; // Felt, world space.
    };
    auto                                              read_carrier(const group_sim_physics& physics, const actor_carrier& carrier, const glm::dvec3& point) const -> std::optional<carrier_reading>;
    auto                                              apply_carry(group_sim_physics& physics) -> void;
    auto                                              apply_terrain_gravity(group_sim_physics& physics) -> void;
    // Actor keys: a vessel's ID, or a walker's ID plus its kind.
    static constexpr uint64_t                         k_walker_key                       = uint64_t{1} << 62;
    static constexpr double                           k_character_walker_bounding_radius = k_character_walker_cylinder_half + k_character_walker_radius;
    auto                                              control_character_walkers(group_sim_physics& physics, uint64_t tick) -> void;
    auto                                              character_walker_reference(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::quat;
    // The gravity the carrier gives, or the terrain's while free.
    auto                                              character_walker_gravity(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::vec3;
    auto                                              turn_hinge(group_sim_physics& physics, vessel_id vessel, structure_part_id part, float degrees) -> void;
    auto                                              operate_seat(group_sim_physics& physics, const simulated_character_walker& walker) -> void;
    auto                                              seat_world_position(const group_sim_physics& physics, vessel_id vessel, structure_part_id part, uint16_t seat) const -> std::optional<glm::dvec3>;
    // Manned, with a run's inputs staged and room for its outputs.
    auto                                              wz_machine_working(const group_sim_physics& physics, vessel_id id, const simulated_vessel& vessel, const crafting_machine_state& state) const -> bool;
    auto                                              wz_manned(const group_sim_physics& physics, vessel_id vessel, structure_part_id part) const -> bool;
    auto                                              placement_blocked(const group_sim_physics& physics, vessel_id ignore, const structure_part& part, glm::dvec3 origin, glm::quat rotation, vessel_id also_ignore = 0) const -> bool;
    std::vector<group_sim_tick>                       m_v_group_sim_tick; // Sorted by ID.
    group_sim_tick_id                                 m_next_group_sim{1};
    vessel_id                                         m_next_vessel{1};
    character_walker_id                               m_next_character_walker{1};
    item_id                                           m_next_item{1};
    vessel_snapshot                                   m_vessel_snapshot;
    std::deque<vessel_snapshot>                       m_vessel_history;
    terrain_system::world                             m_terrain_world;
    task_group                                        m_session_jobs;
    bool                                              m_replica{};
    std::vector<terrain_system::authoritative_region> m_regions;
    struct taken_deposit {
        uint32_t taken{};
        uint64_t revision{};
    };
    std::map<deposit_id, taken_deposit>          m_deposits; // Guarded by m_command_mutex.
    uint64_t                                     m_deposit_revision{};
    std::map<deposit_id, std::optional<deposit>> m_deposit_cache;
    struct snapped_tree {
        uint32_t snapped{};
        uint64_t revision{};
        bool     wz_felled{};
    };
    std::map<tree_id, snapped_tree>                                                               m_trees;                                                      // Guarded by m_command_mutex.
    uint64_t                                                                                      m_tree_revision{};
    std::shared_ptr<const std::set<tree_id>>                                                      m_felled_trees = std::make_shared<const std::set<tree_id>>(); // Guarded by m_command_mutex.
    std::mutex                                                                                    m_terrain_shape_mutex;
    std::unordered_map<terrain_system::chunk_id, terrain_shape, terrain_system::chunk_id::hasher> m_terrain_shapes;
    mutable deterministic_generation_cache<tree_cell_id, std::vector<tree>, tree_cell_id::hasher> m_tree_cells;
    struct pending_command {
        server_command_id id;
        player_id         player;
        command_request   request;
    };
    mutable std::mutex                      m_command_mutex;
    std::unordered_map<player_id, uint64_t> m_players; // Connected.
    std::vector<pending_command>            m_pending_commands;
    std::vector<command_result>             m_results;
    struct registered_player {
        player_identity identity;
        faction_id      faction{};
    };
    struct player_faction {
        std::string                        name;
        std::vector<faction_stance_toward> stances; // Sorted by faction.
    };
    // Every player that ever joined keeps its entry, so its identity finds the same player again.
    std::map<player_id, registered_player> m_registered_players;
    std::map<faction_id, player_faction>   m_player_factions;
    std::vector<faction_state>             m_npc_factions; // From the seed.
    std::set<faction_invitation>           m_faction_invitations;
    faction_id                             m_next_faction{k_first_player_faction};
    faction_roster                         m_faction_roster; // What factions() returns; rebuilt by publish_factions.
    mutable std::once_flag                 m_monoliths_generated;
    mutable glm::dvec3                     m_world_spawn{};
    mutable std::once_flag                 m_world_spawn_generated;
    mutable std::vector<faction_monolith>  m_faction_monoliths;
    player_id                              m_next_player{1};
    server_command_id                      m_next_command{1};
    uint64_t                               m_tick_game_head{};
    bool                                   m_closed{};

public:
    // Loading requests are transient scheduling data, independent of authoritative world edits.
    // Declared after the world so its task group also closes before world destruction.
    terrain_system::world_partition terrain_loading;
};

// Baking starts once this many edits exist. With workers, this many chunks bake as runtime jobs at
// a time; without, this many bake in each tick.
inline constexpr size_t k_terrain_bake_edits  = 4096;
inline constexpr size_t k_terrain_bake_chunks = 2;

// Terrain colliders cover each actor's bounding sphere grown by a margin and by what its speed covers
// in two ticks, up to the lookahead, and stay a second after they are last needed. Unused shapes
// are evicted once the cache passes its size.
inline constexpr double k_terrain_collider_margin    = 1.0;
inline constexpr double k_terrain_collider_lookahead = 16.0;
inline constexpr size_t k_terrain_shape_cache        = 1024;

// Advances the head by one tick_game and brings every group_sim_tick to it. With workers, groups
// step in parallel; the result is the same either way.
auto gameplay_tick(game_state& state, thread_pool* p_workers = nullptr) -> void;
// Whether a foundation in a structure at origin and rotation touches terrain at any of its vertices
// or face centres. A replica throws terrain_system::authoritative_chunk_pending while it lacks a
// chunk there.
auto foundation_touches_terrain(const terrain_system::world& terrain, const structure_part& part, glm::dvec3 origin, glm::quat rotation) -> bool;
auto update_terrain_loading(game_state& state, thread_pool& workers) -> void;
auto character_walker_shape() -> const JPH::Shape*;
auto empty_inventories(container_kind kind) -> std::shared_ptr<const std::vector<inventory_instance>>;
