# Simulation architecture

Status: phase 0 and the phase 1 smoke prototype are implemented.

- `game_state` holds one `group_sim_tick` with one `group_sim_physics`. Time is stored only as
  `tick_game`.
- The physics origin moves with the group, and actors are carried by vessels.
- `character_walker` walks and uses an EVA backpack.
- `cargo_crate` is a loose box, carried like a vessel but never a carrier.
- Characters and crates hold inventories (docs/inventory.md); their contents add to body mass.
- `game_state::hash_state()` digests the simulation, and `--headless-simulate` prints it.
- There is still one physics origin per tick group and one tick group, hence the 32,768 m spawn
  limit around the origin.
- Snapshots carry group membership, carriers, walkers and crates. The F2 explorer shows them.

Names follow semantic big-endian order: the family comes first (`tick_game_glide`,
`group_sim_physics`). Avoid the words listed under [Reserved words](#reserved-words) for anything here.

## Glossary

### Time

| Name | Meaning | Length in `tick_game` |
|---|---|---|
| `tick_game` | The only unit and index of simulation time: 1/60 s, a `uint64` count from world start | 1 |
| `tick_game_physics` | One Jolt step of one `group_sim_physics`, with carry and walker control | always 1 |
| `tick_game_glide` | Reckoning of a `group_sim_tick` while its Jolt world is off | variable, within a sprint |
| `tick_game_circuit` | Implicit integration of one `group_sim_circuit` | variable, whole cadence periods |
| `tick_game_logic` | Evaluation of the controllers in a `group_sim_circuit` | at cadence boundaries with a trigger pending |
| `tick_game_grouping` | Recomputation of `group_sim_tick` membership | every K ticks |

Every advance starts and ends on a `tick_game` boundary. Seconds are derived (`tick / 60`) and
never stored as state; durations such as control expiry are stored as ticks.

### Groups

| Name | Members share | Owns |
|---|---|---|
| `group_sim_tick` | One clock. Members exchange anything only at a common tick. | Its current `tick_game`, lag, its `group_sim_physics` and `group_sim_circuit` set |
| `group_sim_physics` | One Jolt world: everything in it collides with everything | The Jolt world, its moving origin, the actors simulated in it |
| `group_sim_circuit` | One connected fluid, heat and signal graph, solved together | Nodes (tanks, segments, thermal masses), conduits, sensors, actuators, controllers |

Each `group_sim_tick` has exactly one `group_sim_physics`. Interiors are not separate worlds, except
under the `interior_copies` [carry model](#carry-models).

### Other terms

| Term | Meaning |
|---|---|
| actor | A simulated thing with a stable ID: vessel, character, loose object, projectile |
| head tick | The newest `tick_game` the authority has reached |
| lag | Head tick minus a `group_sim_tick`'s tick |
| attended | A `group_sim_tick` that players control or watch. Jolt on, never lags. |
| influence | A vessel's structure bounds grown by 2 m, in its body frame. Actors inside may be carried. |
| carrier | The vessel whose influence currently holds an actor, or none |
| carry | Following the carrier's controlled motion and feeling its local gravity |
| origin velocity | Velocity of a `group_sim_physics` origin. Jolt stores positions and velocities relative to the moving origin. |
| reference epoch | Counter that changes when a walker's yaw and pitch are re-expressed relative to a new carrier |
| stratum (pl. strata) | A family of groups with its own rules and rate, e.g. machines (`group_sim_circuit`), later logistics and AI |
| envelope | A conservative bound an actor cannot leave during an interval, from velocity, maximum thrust and local field strength |
| horizon | The last tick a `group_sim_tick` can reach without outside interaction |
| sprint | One task advancing a lagging `group_sim_tick` many ticks in a row. Every tick is still simulated in full; batching only keeps the group's state in CPU cache. Too many mechanisms are hard to estimate for shortcuts to be trusted. |
| summon | Advance a lagging `group_sim_tick` to a required tick before an interaction, command, edit or save |
| reckoning / glide | Advancing actors without Jolt: free fall in the gravity field, constant angular velocity, no contacts |
| quiescent | Nothing mechanical moves: no thrust, no arms, settled actuators, Jolt bodies asleep. Free fall and resting while landed or docked qualify. |
| cadence | The fixed controller rate; divides 60 Hz (10 Hz = 6 ticks) |
| trigger | A sensor threshold crossing or a scheduled wake-up that makes a controller run |
| sensor, actuator, conduit | Controller input, controller output, `group_sim_circuit` edge |
| `warp_physics` | Running everything, Jolt included, at a few ticks per frame |
| `warp_glide` | Running with Jolt off: glide and `tick_game_circuit` only, at large multipliers |

## Invariants

1. At every tick each actor belongs to exactly one `group_sim_tick` and one `group_sim_physics`.
2. Actors interact only within one `group_sim_physics` at one tick. Anything crossing groups first
   summons the groups involved to a common tick.
3. Batching is unobservable. Membership is a pure function of state: merges are decided from the state at the start of each tick and splits from the state at each `tick_game_grouping`. Variable advances are chosen from state alone, never from frame time or warp speed. Lockstep and sprinted runs of the same input, and serial and parallel stepping, produce the same state hash.
4. Every `group_sim_tick` is at or before the head tick. Attended ones reach the head every server tick.
5. Membership, each group's origin and origin velocity, and the next group ID are saved, so a reload continues the same run. Carriers are not saved; they are recomputed from saved state. Saving summons everything to the head.

## Physics world and origin

All actors of a `group_sim_physics` are bodies in one Jolt world and collide faithfully, as if
interiors did not exist (except under `interior_copies`). Only gravity and the inertial reference
are special; see [Carry](#carry).

Jolt runs in single precision. The world keeps a double-precision origin and an origin velocity.
Each `tick_game_physics`:

- The origin advances by `origin_velocity × dt`. This is exact and Galilean: a uniformly moving
  origin is an inertial frame, so dynamics are unchanged.
- The origin velocity follows the group's mass-weighted mean velocity when they differ by more than
  1 m/s. Body velocities are shifted so absolute velocities are kept.
- The origin is rebased onto the mass-weighted centre when that is more than 256 m away.

So a fleet cruising at 3 km/s keeps small relative positions and velocities in Jolt, with no
jitter. Static bodies cannot follow a moving origin: a world holding terrain colliders keeps its
origin at rest.

## Carry

Each vessel has an influence. An actor's carrier is chosen each tick from the previous tick's
carriers:

- Entry: the reference point (centre of mass) is inside the influence. Exit: more than 1 m outside it.
- Sticky: the current carrier is kept unless a candidate nested inside it also contains the point,
  so stepping into a shuttle parked in a hangar hands over to the shuttle.
- Otherwise the smallest candidate by volume wins, ties to the lowest ID.
- A vessel can only be carried by a strictly larger influence. This rules out cycles.

Before the Jolt step, a carried actor receives the carrier's frame acceleration as a velocity change:

    a = a_C + α_C × r + ω × (ω × r) + 2 ω × v_rel + R_C · (0, −9.81, 0)

`a_C` and `α_C` come from the carrier's known forces only: thrust, terrain gravity unless the
carrier rests on terrain, plus the carrier's own carry. Passengers thus fall with a falling vessel,
and in a landed one feel only its local gravity, as under `interior_copies`.
Carried vessels also receive `α_C` as an angular velocity change. Contacts are not compensated, so
collisions and impacts are felt by the crew.

Local gravity has a reaction, applied to what the actor rests on rather than at a distance:

- An actor rests on a body within 5 cm of it, or on a walker's ground: its carrier or one of the
  carrier's carriers, a free vessel, or another actor that rests itself (a crate stack, a shuttle
  parked in a hangar). Touching only floating things is not rest.
- A resting actor's weight is paid to what it rests on, at the actor's centre of mass, so it
  exerts no net force or torque there.
- In the air, what local gravity gives the actor is owed instead, less any upward thrust (the EVA
  backpack, a carried vessel's engines), and paid on landing. A vessel is not pulled by a character
  falling inside it, a jump nets nothing once the character lands, an actor arriving from outside
  delivers only the momentum it brought, and a vessel hovering on thrust owes nothing. A floating
  actor touching another floating one hands its debt over; one leaving every influence pays its
  debt to the vessel it leaves. The debt is hashed but not saved, like carriers.
- Walking and jumping push the walker's ground back.
- A carrier that rests on something does not fall, so its own local gravity is left out of the
  frame acceleration its actors receive.

Momentum is therefore conserved. The frame terms have no reaction. A free actor feels no local
gravity; terrain gravity pulls it directly ([main.md](main.md#gravity-and-orientation)).

### Carry models

The rules above are one of three carry models under comparison. A world picks one when it is
created (`world_options` in `world_checkpoint`, chosen in New World), keeps it, and sends it to
clients in the welcome.

- `deferred_reaction`: everything above.
- `resting_reaction`: the frame terms and local gravity as above, but local gravity's reaction is
  only the weight of a resting actor, paid to what it rests on. Falls and jumps are not balanced,
  so each one pushes the vessel by the momentum local gravity gave the actor in the air.
- `interior_copies`: each vessel that carries something, directly or through another carrier, has
  its own compact Jolt world in its body coordinates. Its hull is static there and local gravity
  points down. An actor has a copy in the interior of every vessel on its carrier chain, besides
  its body in the outer world. Frame terms are not applied: contents feel nothing of the vessel's
  motion and push nothing on it.
  - A pair of bodies collides only in the interior of the innermost vessel enclosing both (a hull
    is its vessel), or in the outer world when none does. A walker carried by a shuttle but
    standing on the hangar deck beside it stands in the hangar's interior.
  - After every world steps, carried actors settle outermost first. The innermost body touching
    something within 5 cm wins, the carrier's interior when none does, and the others are moved
    to match through the carriers' current poses. The outer world stays the record that snapshots,
    saves and the hash read.
  - Walkers steer in all their bodies, grounded by the innermost that finds ground. Carried
    vessels' thrust reaches every copy.
  - An actor touching things in two worlds at once follows only one of them, which can jitter, for
    example against a shuttle's wall while standing on the hangar deck.

The carry integrates the rotating-frame terms explicitly once per tick. In the headless scenario a
walker standing 1 m off-axis on a vessel spinning at 0.3 rad/s under thrust at 3 km/s drifts about
2 cm in 30 s. The walker controller absorbs this while grounded.

## cargo_crate

A cargo crate is a 0.8 m box of 60 kg with default friction and free rotation. It has no owner;
any player allowed to build may create or remove one. Its carrier is chosen like a vessel's, with
the crate's own volume, and it receives the carrier's linear and angular frame acceleration and
local gravity with its reaction, exactly like a carried vessel. It is never a carrier.

A new crate whose position lies in an influence starts with that vessel's rotation and its velocity
at that point, so it does not hit the walls. Creation is refused when the box would overlap any
body or terrain. On the wire a carried crate's position and rotation are relative to its carrier,
like a walker's.

## character_walker

A character walker is a capsule body: 1.8 m tall, 80 kg, frictionless, rotation locked and set
each tick to `reference · yaw`. `reference` is the carrier's rotation when carried; a free walker
keeps the last one.

- Grounded (a ray hits ground within 0.15 m that faces up within about 53°): steer the velocity
  relative to the ground point toward the requested walking velocity, 4 m/s at up to 30 m/s².
  Jump at 4.5 m/s.
- Not grounded: the EVA backpack accelerates at 5 m/s² along look, right and up.
- Control commands are coalesced like vessel throttle and expire after 15 ticks.
- When the carrier changes, yaw is re-expressed in the new reference and the reference epoch
  increments. Clients adopt the server's yaw and pitch when the epoch changes, and commands with
  a stale epoch keep their movement but not their look.

On the wire a carried walker's position is relative to its carrier's body origin. Clients compose
it with the carrier's interpolated pose, so a walker on a fast vessel does not shimmer.

## Machine stratum

Fluids, heat and automation form `group_sim_circuit`s, independent of Jolt.

- Flow and heat use implicit integration, so step length is bounded by accuracy, not stability.
  The next `tick_game_circuit` length is chosen from the circuit's rate of change, in whole
  cadence periods, capped by the next scheduled trigger.
- Sensors compare against thresholds. A crossing ends the step at the next cadence boundary and
  raises a trigger.
- Controllers run as `tick_game_logic` only at cadence boundaries with a pending trigger. Timers
  and delays schedule their own triggers. A controller with a non-zero integrator stays awake every
  cadence until it settles. The fixed cadence bounds chattering and gives players a stable rate
  to tune against.
- Real time uses the same step choice as warp, so warp never changes an outcome.

Cost scales with triggers, not elapsed time: a settled vessel advances in maximal steps, a
cycling thermostat costs a few triggers per cycle.

### Gas and heat (plan)

The goal is an economy of heating and cooling that players optimize: an engine runs better with a cold intake and hot combustion, but its parts have temperature limits. The model is lumped, with tens of nodes per vessel, solved implicitly as above.

- **Gas nodes:** a volume holding a mass of each species (acid agent, the inert rest of air, combustible vapour, exhaust) and an internal energy. Temperature follows from energy, pressure from the ideal gas law.
- **Conduits:** pipes move mass, and the heat it carries, by pressure difference against a resistance set by length and diameter. See [pipes_and_cables.md](pipes_and_cables.md).
- **Thermal masses:** part walls and coolant.
  - Heat flows by conductance between gas nodes and thermal masses.
  - It flows to the atmosphere by convection, which grows with air density and speed.
  - In vacuum it leaves only by radiation.
- **Combustion:** burns as much combustible as the acid agent present allows.
  - Lean mixtures run cooler.
  - Rich ones waste combustible as unburnt exhaust.
- **Work:** a converter turns heat into work with efficiency `quality * (1 - T_intake / T_combustion)`, a fixed fraction of the ideal limit. A colder intake and hotter combustion both help.
- **Limits:**
  - Every part has a maximum wall temperature. Above it, efficiency falls and damage accumulates.
  - The hot gas heats walls, and coolant loops, radiators and passing air cool them.
  - Intercoolers, radiators and pumps are the player's tools.
- **Atmosphere:** the intake starts from the environment's temperature, pressure and density. Ram compression at speed heats it. High air is cold, which helps, but thin, which hurts.
- **Propulsion modules (proposal):**
  - a converter turns combustible and acid agent into shaft power, exhaust, or both;
  - a rotor turns shaft power into thrust, using air as reaction mass;
  - a nozzle turns exhaust into thrust;
  - a shaft is a circuit domain with spin speed and inertia.

  A turboprop or turbofan is a converter with both outputs.

## Gravity

Gravity is part of world generation. The field is the material density blurred, and gravity
follows its gradient. The field exists (`environment_at`, see
[main.md](main.md#environment)); nothing applies it yet.

- The blurred density is stored per LOD12 chunk on its 1024 m cell corners and sampled with a
  uniform cubic B-spline. Gravity is the exact gradient of a potential that is a function of the
  interpolated value, so it is conservative and long glides keep their energy.
- Chunks are generated on first use on the calling thread (about 0.3 s near a surface), cached
  process-wide and never evicted. Terraform edits do not change them.
- Jolt's global gravity stays zero. `group_sim_physics` apply the field as a per-body
  force each `tick_game_physics`; glide integrates the same field with a symplectic method in steps
  chosen from state, in whole `tick_game`s.
- A carried actor feels the field through its carrier's acceleration and the vessel's local gravity
  instead, so artificial gravity stays free.
- Landed and docked vessels rest: they hold their pose relative to terrain or their dock and do not
  glide until disturbed.

## Scheduling

Each server tick:

1. Advance the head tick and apply commands. Commands target attended groups, already at the head.
2. Per attended `group_sim_physics`: follow the origin, apply thrust, update carriers, control
   walkers, apply carry, step Jolt. Run the due `tick_game_circuit` and `tick_game_logic`. One task
   per group.
3. Submit sprints for unattended `group_sim_tick`s whose lag reached a full sprint and whose horizon
   allows it, spread across frames.
4. Before stepping, merge groups that could touch this tick. At each `tick_game_grouping`, split groups that have drifted apart; see [Grouping](#grouping). With lag, envelopes (stretched for lag) replace the velocity bounds used there.
5. An actor leaving its envelope halts its sprint; neighbours are summoned and membership is
   recomputed at that tick.

Unattended `group_sim_tick`s have no Jolt world. Their vessels glide, and carried actors are held
at their pose relative to the carrier. Attending summons the group to the head and rebuilds its
Jolt world from actor state at a `tick_game_grouping`; releasing writes bodies back and destroys
the world.

Immutable shapes are shared across worlds. Each world has its own temp allocator and single-threaded Jolt job system, so worlds step in parallel as runtime jobs on `thread_pool`, with the calling thread stepping the first group. Per-world body capacity should later be sized small and grown or pooled.

### Grouping

Each actor is a bounding sphere: a vessel's structure radius plus the influence margin, a walker's capsule, a crate's box diagonal. Two actors are linked when the gap between their spheres is less than a margin plus twice their relative speed over a horizon:

| Check | When | Margin | Horizon |
|---|---|---|---|
| Merge | Every tick, before stepping | 4 m | 1 tick |
| Split | Each `tick_game_grouping` (K = 20) | 32 m | K ticks |

An actor is also linked to its carrier and to the vessel whose station it mans. The larger split margin keeps actors that drift slowly at the edge from merging and splitting repeatedly.

- Merge: linked groups join the one with the most actors, ties going to the lowest ID.
- Split: the connected components of a group become groups. The largest stays in the group; each other component gets a new group whose origin is its mean position and whose origin velocity is its mean velocity.
- Spawns join every group they would merge with, or start a new group at the spawn point.

Bodies move between worlds with their absolute pose and motion converted through double precision. Contacts are not carried over, so a merge or split costs one tick of Jolt warm starting at most. Actors cannot be closer than the merge margin while in different groups, so commands that need reach (stations, inventories) treat another group as out of reach.

## Warp

- `warp_physics` is always allowed, at a small multiplier bounded by CPU.
- `warp_glide` is allowed when every attended vessel is quiescent: in free fall, landed or docked.
  Hovering or thrusting against gravity is not quiescent. Badly tuned controllers that never settle keep a
  vessel from being quiescent, so warp is refused rather than hiding them.
- `warp_glide` ends at the tick when an envelope approaches terrain or another actor, or when an
  actuator starts a mechanism; Jolt resumes at that tick boundary.
- In multiplayer, warp requires every player's vessels to qualify. A `group_sim_circuit` that keeps
  triggering slows warp for everyone, so the client should show which one.

## Phases

| Phase | Work | Done when |
|---|---|---|
| 0. Extract | Time as `tick_game`, one `group_sim_tick` with one `group_sim_physics`, state hashing | Done |
| 1. Carry | Moving origin, influence and carriers, carry, `character_walker` with EVA, `cargo_crate` | Smoke prototype done. Remaining: airlocks as compartments (needs phase 2 pressure), carry tuning |
| 2. Machine stratum | `group_sim_circuit`, implicit flow and heat, sensors, triggers, cadence, controllers | Same results at forced 1-cadence steps and at chosen steps, within tolerance |
| 3. Many tick groups | Per-group origin (removes the 32 km limit), `tick_game_grouping`, merge and split, parallel stepping, saved groups | Done: serial and parallel hashes equal in `--headless-simulate`. Envelopes wait for phase 4. |
| G. Gravity | Field from world generation, per-body force | Free-fall paths match between Jolt and glide within tolerance; needed before A and phase 4 |
| A. Air | Density by altitude, buoyancy, drag, control-surface forces, terrain colliders; see [flight.md](flight.md) | The first airship lifts off, trims, turns and lands |
| 4. Lag and warp | Attend and release, glide, sprints, summons, `warp_physics`, `warp_glide` | Lockstep and sprinted hashes equal |
| 5. Further strata | Logistics, AI, [jobs](jobs.md) and pathfinding | |

## Open questions

- Maximum lag (suggested 300) and maximum sprint (100). `tick_game_grouping` uses K = 20.
- Controller cadence (suggested 10 Hz). Fixed once players tune controllers against it.
- Exactly what makes a `group_sim_tick` attended: player vessels and focus, plus which radius.
- Unattended actors whose envelopes meet: pass through (suggested) or become attended.
- Influence as convex hulls or compartment boxes instead of one bounding box per vessel.
- Whether contacts should feed the carrier's acceleration (more accurate carry, but crew stop
  feeling impacts).
- How terrain colliders coexist with a moving origin: kinematic terrain, or keeping the origin at
  rest near terrain. Needed for landing (phase A).
- Whether terrain edits update the field (at `tick_game_grouping`) or it stays as generated, when
  to evict environment chunks, and whether to generate them ahead of moving vessels on workers.

## Reserved words

Already used with other meanings; do not reuse in this design:

- Terrain: chunk, cell, region, world_partition, interest, root, junction
- Perf: zone, timeline, event
- Jolt: layer, island, step, phase, kinematic, active, sleep
- Tasks and parts: `task_group`, `structure_rigid_group` (suffix `_group`, outside the `group_` family)
- Rendering and UI: frame, snapshot, bubble, present, sample
- Other: world (`physics_world`, `terrain_world`, `world_anchor`), control (`control_until`,
  `player_game_control_mode`), clock (`std::chrono`), network (`src/network`), burst and catch-up
  (client frame loop), anchor, host

Client names using "tick" for non-simulation work should be renamed when touched:
`client_session::tick_local`.
