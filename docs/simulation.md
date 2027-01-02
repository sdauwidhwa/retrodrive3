# Simulation architecture

Status: phases 0 and 3 and the phase 1 smoke prototype are implemented.

- `game_state` holds simulation groups, merged and split by [Grouping](#grouping) and stepped in parallel; each `group_sim_tick` has one `group_sim_physics`. Time is stored only as `tick_game`.
- Each group's physics origin moves with it, and actors are carried by vessels.
- `character_walker` walks and uses an EVA backpack.
- Loose parts, such as the cargo crate, are one-part vessels.
- Characters and parts with storage hold inventories (docs/inventory.md); their contents add to body mass.
- `game_state::hash_state()` digests the simulation, and `headless-simulate` prints it. Windows and Linux builds of the same sources print the same hashes ([Deterministic math](#deterministic-math)).
- Snapshots carry group membership, carriers and walkers. The F2 explorer shows them.

Names follow semantic big-endian order: the family comes first (`tick_game_glide`, `group_sim_physics`). Avoid the words listed under [Reserved words](#reserved-words) for anything here.

## Glossary

### Time

| Name | Meaning | Length in `tick_game` |
|---|---|---|
| `tick_game` | The only unit and index of simulation time: one over the world's tick rate (60 per second by default, fixed when the world is created), a `uint64` count from world start | 1 |
| `tick_game_physics` | One Jolt step of one `group_sim_physics`, with carry and walker control | always 1 |
| `tick_game_glide` | Reckoning of a `group_sim_tick` while its Jolt world is off | variable, within a sprint |
| `tick_game_circuit` | Implicit integration of one `group_sim_circuit` | variable, whole cadence periods |
| `tick_game_logic` | Evaluation of the controllers in a `group_sim_circuit` | at cadence boundaries with a trigger pending |
| `tick_game_grouping` | Recomputation of `group_sim_tick` membership | every K ticks, a world engine setting |

Every advance starts and ends on a `tick_game` boundary. Seconds are derived (`tick` over the tick rate) and never stored as state; durations such as control expiry are stored as ticks.

### Groups

| Name | Members share | Owns |
|---|---|---|
| `group_sim_tick` | One clock. Members exchange anything only at a common tick. | Its current `tick_game`, lag, its `group_sim_physics` and `group_sim_circuit` set |
| `group_sim_physics` | One Jolt world: everything in it collides with everything | The Jolt world, its moving origin, the actors simulated in it |
| `group_sim_circuit` | One connected fluid, heat and signal graph, solved together | Nodes (tanks, segments, thermal masses), conduits, sensors, actuators, controllers |

Each `group_sim_tick` has exactly one `group_sim_physics`. Interiors are not separate worlds.

### Other terms

| Term | Meaning |
|---|---|
| actor | A simulated thing with a stable ID: vessel, character, loose object, projectile |
| head tick | The newest `tick_game` the authority has reached |
| lag | Head tick minus a `group_sim_tick`'s tick |
| attended | A `group_sim_tick` that players control or watch. Jolt on, never lags. |
| compartment | An enclosed space a part declares, as a box in part coordinates whose -Y is down. Actors inside may be carried. |
| carrier | The compartment that currently holds an actor, the seat it mans outside every compartment, or none |
| carry | Following the controlled motion of the carrier's body and feeling the gravity it gives |
| origin velocity | Velocity of a `group_sim_physics` origin. Jolt stores positions and velocities relative to the moving origin. |
| reference epoch | Counter that changes when a walker's yaw and pitch are re-expressed relative to a new carrier body |
| stratum (pl. strata) | A family of groups with its own rules and rate, e.g. machines (`group_sim_circuit`), later logistics and AI |
| envelope | A conservative bound an actor cannot leave during an interval, from velocity, maximum thrust and local field strength |
| horizon | The last tick a `group_sim_tick` can reach without outside interaction |
| sprint | One task advancing a lagging `group_sim_tick` many ticks in a row. Every tick is still simulated in full; batching only keeps the group's state in CPU cache. Too many mechanisms are hard to estimate for shortcuts to be trusted. |
| summon | Advance a lagging `group_sim_tick` to a required tick before an interaction, command, edit or save |
| reckoning / glide | Advancing actors without Jolt: free fall in the gravity field, constant angular velocity, no contacts |
| quiescent | Nothing mechanical moves: no thrust, no arms, settled actuators, Jolt bodies asleep. Free fall and resting while landed or docked qualify. |
| cadence | The fixed controller rate, a whole number of ticks (10 Hz = 6 ticks at 60 per second) |
| trigger | A sensor threshold crossing or a scheduled wake-up that makes a controller run |
| sensor, actuator, conduit | Controller input, controller output, `group_sim_circuit` edge |
| `warp_physics` | Running everything, Jolt included, at a few ticks per frame |
| `warp_glide` | Running with Jolt off: glide and `tick_game_circuit` only, at large multipliers |

## Invariants

1. At every tick each actor belongs to exactly one `group_sim_tick` and one `group_sim_physics`.
2. Actors interact only within one `group_sim_physics` at one tick. Anything crossing groups first summons the groups involved to a common tick.
3. Batching is unobservable. Membership is a pure function of state: merges are decided from the state at the start of each tick and splits from the state at each `tick_game_grouping`. Variable advances are chosen from state alone, never from frame time or warp speed. Lockstep and sprinted runs of the same input, and serial and parallel stepping, produce the same state hash.
4. Every `group_sim_tick` is at or before the head tick. Attended ones reach the head every server tick.
5. Membership, each group's origin and origin velocity, and the next group ID are saved, so a reload continues the same run. Carriers are not saved; they are recomputed from saved state. Saving summons everything to the head.

## Deterministic math

Windows and Linux builds of the same sources compute the same bits, so state hashes agree across platforms and replicas on either platform generate the same terrain.

Terrain and seeded content reach replicas only as their inputs, so they must match exactly. Simulated state may rely on this to need fewer corrections, to check a client's local authority by replaying its inputs, and to skip sending what a client computes itself. No protocol may depend on it for correctness: everything a client simulates stays correctable by authority state, so a broken guarantee costs corrections, not a broken game.

- **Math functions.** Code outside `target-client` calls `deterministic_math` (`utils/deterministic_math.hpp`) instead of `<cmath>`'s and glm's `sin`, `cos`, `asin`, `acos`, `atan2`, `exp` and `log`, with `angle_axis` and `slerp` in place of `glm::angleAxis` and `glm::slerp`. The platforms' math libraries round some results differently, and each picks its code path by CPU. The functions are musl 1.2.5's, vendored in `src/third-party/musl` and compiled with `-ffp-contract=off`. Exact operations such as `sqrt`, `floor`, `fma` and `ldexp` stay in `<cmath>`. Another function needs its musl file added.
- **Contraction.** Jolt is compiled with `-ffp-contract=on` on every platform: `fast` fuses across inlined calls, and inlining differs between the Windows and Linux calling conventions. Game code keeps clang's default, `on`.
- **One draw per statement.** Operands of one expression and arguments of one call are evaluated in no fixed order, and clang evaluates call arguments right to left on Windows. Calls whose order matters, such as random draws, go in separate statements. Braced initializer lists are evaluated left to right.
- **Test.** CTest's `deterministic_math` hashes every function's result bits over fixed inputs against a constant and checks each result within 2 units in the last place of the platform's.

## Physics world and origin

All actors of a `group_sim_physics` are bodies in one Jolt world and collide faithfully, as if interiors did not exist. Only gravity and the inertial reference are special; see [Carry](#carry).

Jolt runs in single precision. The world keeps a double-precision origin and an origin velocity. Each `tick_game_physics`:

- The origin advances by `origin_velocity × dt`. This is exact and Galilean: a uniformly moving origin is an inertial frame, so dynamics are unchanged.
- The origin velocity follows the group's mass-weighted mean velocity when they differ by more than 1 m/s. Body velocities are shifted so absolute velocities are kept.
- The origin is rebased onto the mass-weighted centre when that is more than 256 m away.

So a fleet cruising at 3 km/s keeps small relative positions and velocities in Jolt, with no jitter. Static bodies cannot follow a moving origin: a world holding terrain colliders or a building ([construction.md](construction.md#starting-vessels-and-buildings)) keeps its origin at rest, and a group a building moves into stops its origin first.

## Carry

Only compartments carry. Part records declare them: a part with written-out pieces lists boxes in a `compartment` module, and the corridor shape kinds make one per segment from their section. A hull section and every corridor share the 2.84 × 2.34 m inside of the 3 × 2.5 m section, so they join into one walkable space. Open frames, engines and antennas carry nothing: an actor passing close to them is not dragged along, and one standing on an open deck is held only by friction and gravity.

An actor's carrier is chosen each tick from the previous tick's carriers:

- Entry: the reference point (centre of mass) is inside a compartment. Exit: more than 0.5 m outside it, so the overlap where two compartments meet does not flicker.
- Sticky: the current compartment is kept unless one of a vessel nested inside its vessel also contains the point, so stepping into a shuttle parked in a hangar hands over to the shuttle.
- Otherwise the smallest compartment by volume wins, ties to the lowest vessel ID, then part and compartment order.
- A vessel can only be carried by a compartment larger than its structure bounds. This rules out cycles. No vanilla part has one yet.
- A character on a seat outside every compartment is carried by the seat's part while it is in an action state operating the seat: it follows the part's body and feels the terrain gravity the vessel does not pass on, so none in space and the full pull on a landed vessel.

A compartment belongs to one segment of its part, so its body is that segment's body. Before the Jolt step, a carried actor receives the frame acceleration of that body as a velocity change:

    a = a_C + α_C × r + ω × (ω × r) + 2 ω × v_rel + g

`a_C` is the vessel's known forces over its whole mass: thrust on any body, terrain gravity unless the vessel rests on terrain, plus the vessel's own carry. `α_C` is the body's known torque over its inertia, and `ω` its angular velocity. `g` is 9.81 m/s² along the compartment's -Y, so a hull section built on its side has its own floor. Passengers thus fall with a falling vessel, and in a landed one feel only its local gravity. Carried vessels also receive `α_C` as an angular velocity change, on every body. Contacts and hinges are not compensated, so collisions and impacts are felt by the crew, and a character slides a little while a hinge swings: 0.2 m over a 45° swing in the headless check, which the walker controller then absorbs.

Local gravity has a reaction, applied to what the actor rests on rather than at a distance:

- An actor rests on a body within 5 cm of it, or on a walker's ground: a body of its carrier's vessel or of one of that vessel's carriers, a free vessel, or another actor that rests itself (a crate stack, a shuttle parked in a hangar). Touching only floating things is not rest.
- A resting actor's weight is paid to what it rests on, at the actor's centre of mass, so it exerts no net force or torque there.
- In the air, what local gravity gives the actor is owed instead, less any upward thrust (the EVA backpack, a carried vessel's engines), and paid on landing. A vessel is not pulled by a character falling inside it, a jump nets nothing once the character lands, an actor arriving from outside delivers only the momentum it brought, and a vessel hovering on thrust owes nothing. A floating actor touching another floating one hands its debt over; one leaving every compartment pays its debt to the body it leaves. The debt is hashed but not saved, like carriers.
- Walking and jumping push the walker's ground back.
- A carrier that rests on something does not fall, so its own local gravity is left out of the frame acceleration its actors receive.

Momentum is therefore conserved. The frame terms have no reaction. A free actor feels no local gravity; terrain gravity pulls it directly ([main.md](main.md#gravity-and-orientation)).

### Carry models

The rules above are one of two carry models under comparison. A world picks one when it is created (`world_options` in `world_checkpoint`, chosen in New World), keeps it, and sends it to clients in the welcome.

- `deferred_reaction`: everything above.
- `resting_reaction`: the frame terms and local gravity as above, but local gravity's reaction is only the weight of a resting actor, paid to what it rests on. Falls and jumps are not balanced, so each one pushes the vessel by the momentum local gravity gave the actor in the air.

The carry integrates the rotating-frame terms explicitly once per tick. In the headless scenario a walker standing 2.7 m off-axis in a hull section on a vessel spinning at 0.3 rad/s under thrust at 3 km/s drifts about 1.7 cm in 9 s. The walker controller absorbs this while grounded.

## Loose parts

A loose part, such as a cargo crate, is a one-part vessel: carried, grouped, saved and sent like any vessel. A new vessel whose position lies in a compartment starts with the velocity of the compartment's body at that point, so it doesn't slam into the walls; its rotation is the one asked for. Attaching merges a loose one-part vessel into a structure, and detaching takes a part off as one, moving as its body did at that point ([furniture.md](furniture.md)).

## character_walker

A character walker is a capsule body: 1.8 m tall, 80 kg, frictionless, rotation locked and set each tick to `reference · yaw`. `reference` is the rotation of the carrier's body when carried; a free walker keeps the last one.

- Grounded (a ray hits ground within 0.15 m that faces up within about 53°): steer the velocity relative to the ground point toward the requested walking velocity, 4 m/s at up to 30 m/s². Jump at 4.5 m/s.
- Not grounded: the EVA backpack accelerates at 5 m/s² along look, right and up.
- Control commands are coalesced like vessel throttle and expire after 15 ticks.
- When the carrier's body changes, yaw is re-expressed in the new reference and the reference epoch increments. Moving between compartments of one body keeps the reference; the view then levels to the new gravity. Clients adopt the server's yaw and pitch when the epoch changes, and commands with a stale epoch keep their movement but not their look.

On the wire a carried walker's position is relative to its carrier body's origin, with the felt gravity in that frame. Clients compose it with the body's interpolated pose, so a walker on a fast vessel does not shimmer.

## Machine stratum

Fluids, heat and automation form `group_sim_circuit`s, independent of Jolt.

- Flow and heat use implicit integration, so step length is bounded by accuracy, not stability. The next `tick_game_circuit` length is chosen from the circuit's rate of change, in whole cadence periods, capped by the next scheduled trigger.
- Sensors compare against thresholds. A crossing ends the step at the next cadence boundary and raises a trigger.
- Controllers run as `tick_game_logic` only at cadence boundaries with a pending trigger. Timers and delays schedule their own triggers. A controller with a non-zero integrator stays awake every cadence until it settles. The fixed cadence bounds chattering and gives players a stable rate to tune against.
- Real time uses the same step choice as warp, so warp never changes an outcome.

Cost scales with triggers, not elapsed time: a settled vessel advances in maximal steps, a cycling thermostat costs a few triggers per cycle.

### Gas and heat (plan)

The goal is an economy of heating and cooling that players optimize: an engine runs better with a cold intake and hot combustion, but its parts have temperature limits. The model is lumped, with tens of nodes per vessel, solved implicitly as above.

- **Gas nodes:** a volume holding a mass of each species (acid agent, the inert rest of air, combustible vapour, exhaust) and an internal energy. Temperature follows from energy, pressure from the ideal gas law.
- **Conduits:** pipes move mass, and the heat it carries, by pressure difference against a resistance set by length and diameter. They hold nothing; see [Fluids](#fluids-plan) and [pipes_and_cables.md](pipes_and_cables.md).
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

### Fluids (plan)

Liquids for hydraulics and for producing liquid substances, alongside the gases above, with phase change, mixtures and separation. The mixture rules were decided 2027-01-01; values marked proposed are not.

- **Components.** Every substance is a mixture of components, which are data records: density, family, melting and boiling points, molar mass, heat capacity per phase, solubility in water, viscosity and its modules ([Component modules](#component-modules-plan)). "Wine" or "diesel" is a composition, not a record. Latent heats follow from the melting and boiling points instead of being recorded: `13 · R · T_boil / molar mass` to vaporise and `2.6 · R · T_melt / molar mass` to melt, within a few percent of water's.
- **Pipes hold nothing.** A pipe has friction from its length and diameter, but no volume: what enters one end leaves the other in the same step. So there is no transport delay, nothing is stranded in pipes, and a pipe network is solved like a power grid, with pressure for voltage and flow for current. Junctions and fittings hold nothing either. A pipe carries whatever enters it, gas and liquid alike; the node receiving it sorts out the phases.
- **Nodes that hold substance** are tanks, machine reservoirs, hydraulic cylinders and accumulators; the gas nodes above are the same nodes. Each holds the solid, liquid and gas mass of each component and one internal energy; temperature, pressure, layers and shares are derived. At a melting or boiling point, heat goes into the phase change before temperature moves, so thawing a frozen tank takes time and fuel, and keeping molten salt molten takes steady heat.
- **Evaporation and condensation** follow Raoult's law: each component's vapour pressure over a mixture is its molar share of the liquid layer times its own vapour pressure, which its boiling point alone gives: `p = 1 atm · e^(13 · (1 − T_boil / T))`. Each step moves the gas toward that balance at a rate rather than solving it exactly. A heated sealed tank builds pressure toward its rating.
- **Distillation and cascades.** Volatile components enrich the vapour, the more so the further apart the boiling points are. Stills in series, each returning its leftovers to the one before, trade more machines for purity, and each still trades yield for purity. Calculated for equal parts boiling at 400 K and 500 K, recovering 80% of the lighter: one still gives 82% purity, two 96%, three 99.5%. Close boilers, such as ethanol and water, gain at most a factor of about 2.2 in their ratio per still.
- **Layers.** Under the vessel's apparent gravity a node settles into layers by density: solids sink, or float when lighter; liquids layer by family; gas sits on top. There are four liquid families, watery, oily, molten metal and slag: liquids of one family always mix, liquids of different families never do. Layer heights treat the node as a column along gravity, its volume spread evenly over its height in that direction; this is approximate by design. A node's pressure is its gas's plus the head of the liquid above each socket.
- **Metals melt together.** Mixed metals melt and freeze as one, at the average of their melting points by share, or gentle heating would separate an alloy for free. How they become alloys is in [crafting.md](crafting.md#alloys).
- **Dissolving.** A soluble solid, such as salt, dissolves up to its solubility per mass of water and counts as watery liquid; what is over it lies as a solid, so boiling brine dry leaves salt.
- **Sockets draw by height.** A socket takes from the layer at its height, so a socket below the surface gives liquid and one above it gas. Without apparent gravity there are no layers and a socket draws a mix of every fluid phase in proportion; bladders or settling thrust fix that.
- **Solids never flow.** They stay in their node, settled by density, until melted or dissolved, and enter and leave as items through machines such as melters, hoppers and scrapers.
- **Mixtures of solids** other than formed metal are never loose items. Scraped out as powder they go into a container item, a sack or jar, which carries their composition as a bottle does a liquid's ([inventory.md](inventory.md#substances-in-container-items-plan)). Scraping never separates anything: salt is separated from mineral residue by dissolving it, draining the brine and boiling that dry.
- **Flow.** Each step, given the pressures of the holding nodes and of pumps, one solve gives the pressure at every junction and the flow through every pipe. Friction grows with the square of flow, so the solve uses each pipe's resistance at the previous step's flow. The holding nodes then integrate their masses and energies.
- **Mixing.** A pipe carries the mixture of the layer it draws from. A junction carries the flow-weighted mix of what flows into it. Mixing is never forbidden: hooking sewage to drinking water contaminates it.
- **Reactions** run inside any node. Each is a data record naming its one to three ingredients, its products, a temperature range, a rate and its heat; a node checks each record for its ingredients and temperature, so components are never checked in pairs and a combination no record names does nothing. Fermenting sugar to ethanol, with a little methanol, burning, and a fuel vapour exploding in a tank are all such records. Brewing, then distilling in a cascade to strip methanol and concentrate flavours, needs nothing more.
- **Quality and waste.** An engine or burner judges its feed by properties, never by a list of components: the usable share is the mass share that burns and boils below the consumer's limit. It runs fully above one usable share and stalls below another (proposed 95% and 80% for light engines), so a new component works without editing any engine. Proposed limits: light engine 450 K, heavy engine 650 K, burner 700 K. Cooking oil, boiling at about 600 K, thus spoils a light engine's fuel and runs a heavy engine or burner, and since it mixes with light oil only distilling takes it out. Water does not burn, so it is never usable. Recipes name the components they need and a minimum purity.
- **Materials (later).** Harsh components corrode pipes, tanks and machines not built for them, wearing them toward leaks; some consumers accept only what passed through food-grade parts.
- **Crude oil** (proposed) comes from underground cores as a composition: 40% light oil (boils at 400 K), 35% heavy oil (500 K), 22% water and 3% silver salts. Raw it runs a burner poorly; settled, its brine drains off below; distilled, it gives engine fuel. Water comes from aquifers and ice. Every natural source is listed in [mixtures.md](mixtures.md#natural-liquids-planned), where each deposit draws its own composition.
- **Order.** Liquids with tanks, pumps, valves and layers come first, then heat and gas, then stills and fuel use. Pipe walls, clogging, corrosion and hydraulics come after those.
- **Fuel use (decided 2027-01-01).** Once fuel exists, propeller engines, burners and rocket engines need it by default; a world option keeps them running without.

**Pipe walls and clogging**

- **Wall temperature.** Each pipe has a wall temperature: a small heat store exchanging heat with its surroundings and with what flows through it. Fluid leaves a pipe at `T_out = T_wall + (T_in − T_wall) · e^(−UA / (ṁ c))`, so a fast flow keeps its heat and a trickle takes on the wall's temperature. The heat the fluid loses or gains goes into the wall. Insulation and heat tracing are the player's tools.
- **Clogging.** When the fluid leaving a pipe is colder than the melting point of any component making up more than a small share of it (proposed 2%), the pipe clogs and passes nothing. The pipe still holds nothing, so a clog loses no material and clearing one returns none. A clogged pipe stays cold and clogged until its wall is heated above that melting point, or a character clears it by hand; cleared while the wall is still cold, it clogs again under a slow flow. Starting a slow flow of a meltable substance into a cold pipe clogs it at once, so lines are warmed before use.
- **Thickening (proposal).** Within a few degrees above the clogging temperature, friction rises steeply, so players see pressure climb before a line blocks.
- **Hydraulics.** A positive-displacement pump moves fluid in proportion to its shaft's speed, and a hydraulic motor or cylinder moves in proportion to the fluid it takes. With the liquid incompressible, a hydraulic line couples them rigidly, like a gear: pump and motor become rows of the [network solve](#network-solve-plan), and the line's pressure is the force between them, as torque is at a gear mesh. Friction adds loss.
- **Accumulators** are the only give in a hydraulic circuit: a gas-charged volume that stores energy and smooths pressure.
- **Limits.** Pipes, tanks, pumps and cylinders have pressure ratings, beyond which they leak and then burst. A positive-displacement pump pushing into a closed valve with no relief valve or accumulator raises pressure without bound within a step and bursts something: the hydraulic version of a jam. Relief valves cap pressure by opening.
- **Actuation.** Hydraulic cylinders work clutches, brakes, valves and controls; their force is pressure times area, and they take fluid to move, so starving them makes actuation slow or weak.

### Component modules (plan)

Decided 2027-01-01. What a component is good for, beyond its physical properties, is a list of modules on its record, as on items and parts. Modules carry amounts, which a bare tag could not: a poison says which debuff and how much is harmful.

| Module | Holds | Read by |
|---|---|---|
| fuel | Heating value | Engines, burners |
| nutrition | Nutrients per kilogram, hydration among them | Digestion |
| poison | Debuff, harmful dose | Digestion |
| psychic charge | Energy per kilogram | Psychic machines |

- **Several at once.** Cooking oil is fuel and nutrition; ethanol is fuel, nutrition and mild poison.
- **Not modules.** Dissolving follows from the liquid family and solubility. A recipe names a component directly; a group such as "cooking fat" is added only once several components should be interchangeable.
- **Stored charge is another component.** A substance that stores energy, such as a psychic capacitor substance, is two components, charged and uncharged, which charging and discharging turn into each other. Half charged is a mixture of both, so nodes need no further state.
- **When.** Each module is added together with the system that reads it, fuel first. Characters have no hunger, health or enjoyment yet.

**Digestion.** Each component of what a character eats or drinks acts by its own mass, so any mixture works:

- Nutrition adds its nutrients.
- Poison adds to a dose in the body, which clears over time; its debuff starts above a threshold, so traces are harmless. Poison alone does not lower enjoyment, so it goes unnoticed.
- A component with neither lowers enjoyment by its share of the meal. A seasoning module, for what improves food in small shares, such as salt, may come later.
- Solid food follows the same rule (proposed): its item record lists the components it is made of.

### Shafts and wheels (plan)

- **Shafts are lumped state, not Jolt constraints.** Each rigid rotating member has a speed and an inertia; gears, shafts and locked clutches are linear rules between speeds, solved by the [network solve](#network-solve-plan). The vessel stays one rigid body. Members store energy in their spin, and their loads depend on their speed. Only speeds are tracked, never angles. Synchronous machines lock members to an AC grid; see [Power](#power-plan).
- **Gears, planetaries and differentials.** A gear pair is one rule between two speeds. A planetary set is one rule between three: `Z_sun · ω_sun + Z_ring · ω_ring = (Z_sun + Z_ring) · ω_carrier`, with Z the tooth counts; a differential is the case with equal outputs. Planetaries let several sources drive one output, as in a power-split drive: engine on the carrier, motor-generator on the sun, wheels on the ring. The planetary fixes the torque ratio but not the speeds, so something, usually the motor-generator, must hold one member, or the engine just spins the free one.
- **Clutches and brakes.** A locked clutch is a rule that two members turn together; a locked brake holds a member still. Shifting a gearbox switches these rules. A slipping clutch is no rule: it passes a friction torque up to a capacity set by its actuation, turns the slip power into heat, and locks once the speeds meet. Locking members turning at different speeds merges them like a [breaker](#power-plan): angular momentum is kept and the lost energy damages the parts, so bad timing costs in proportion to how bad it was.
- **Actuators** draw hydraulic, electric or shaft power and take time to move. Underpowered, a clutch engages slowly or slips.
- **Losses and ratings.** Shafts by length, universal joints by their angle and gearboxes per stage add drag torque growing with speed, so short, straight transmissions pay. Every shaft kind, joint, gearbox and clutch has a rated torque, checked against the torque the network solve finds through it. Above it the part wears, then breaks, splitting the circuit. Joints wear faster the steeper they bend.
- **Loops and jams.** Circuits may contain loops ([pipes_and_cables.md](pipes_and_cables.md#shafts)). A loop whose ratios multiply to one is redundant, and each shaft's compliance by length splits torque among its paths. A loop whose ratios don't, such as two gears of one gearbox engaged together, can only be met with everything stopped: the solve stops it within one step with a torque spike far above any rating, and something breaks. Jams need no detection of their own.
- **Electric motors** join both networks: their torque depends on the voltage at their terminals and on their speed. Each step solves the grid, applies motor torques to the shafts, then solves the shafts; motor draw feeds the next grid solve.
- **Wheels** load a shaft: drive torque goes in, the wheels' resistance comes back. Wheel contact uses Jolt's `VehicleConstraint` on the vessel's single body (ray-cast wheels), not hinged wheel bodies, with a custom vehicle controller that takes wheel torques from the shaft network and returns wheel speeds. Each wheel is a member, so differentials and slipping wheels fall out of the network solve. A shaft geared to wheels steps every physics tick.
- **First shaft parts (decided 2026-12-30).** The first source is a hand crank: a part with a seat on which a character turns the shaft with steady human power. The first loads are a shaft propeller (thrust from shaft power; the propeller engine stays as it is), a flywheel that only stores spin, and a clockwork spring that stores what it is wound with and gives it back as torque.
- **How they are worked (decided 2026-12-30).** A character on the crank's seat holds its axis key (D, or A backwards) to deliver steady human power, about 100 W, with more torque at low speed and less as the shaft spins up; letting go stops pushing and the shaft coasts. The clockwork spring is a plain torsion spring with no lock: it pushes back on whatever winds it as soon as that stops. Above its rated torque a shaft connection, gearbox or spring takes damage each second in proportion to how far over it is; at 1 a shaft connection is removed, splitting the transmission, and a part is destroyed as by any damage ([roadmap.md](roadmap.md#damage)).
- **First solve (decided 2026-12-30).** Without clutches every rule between speeds is rigid, so each transmission (sockets joined by shafts, inside parts and through gearbox ratios) has one speed, every member a fixed multiple of it. Each tick integrates it implicitly against the inertia of its members, the crank, drag and the springs, so stiff springs stay stable; torque through each shaft and gearbox follows from where power enters and leaves along a spanning tree, so the paths of a loop whose ratios multiply to one are not yet shared by compliance. A loop whose ratios don't is jammed: it does not turn, and what drives it overloads the parts in it. The general dense solve comes with clutches, planetaries and hydraulics.
- **Built (2026-12-30): crank, flywheel, spring.** A part's port-less shaft sockets of one kind are one rotor, its modules' `inertia` that rotor's. Transmissions are found again whenever a vessel's layout changes, each taking its speed from the first of its sockets that turned before, so removing a part keeps what still turns. The authority keeps each turning transmission's speed by its lowest socket and each wound spring's angle, in the vessel's saved state and snapshots; the inspector's part Summary shows a rotor's Turning and a spring's Wound. The Hand crank gives `stall_torque` falling linearly to nothing at `free_speed` while its seat's Crank axis is held, its full torque when driven backward, nothing when let go; the Flywheel adds `drag` torque in proportion to speed; the Clockwork spring pushes back `stiffness` times its wind. The Shaft propeller (built the same day) pushes along `thrust_direction` with `thrust_coefficient` times its speed squared and takes `torque_coefficient` times its speed squared off the shaft, both scaled by the air's density over sea level's; the thrust follows the speed the last tick left, and the drag torque enters the step as damping at the speed it starts with. How it meets moving air is under [Wind](#wind). Ratings and wear (built the same day): shaft connection kinds, gearboxes (at their most loaded port) and clockwork springs have a `torque_rating`; light shafts and light gearboxes 150 N·m, the step gearbox 600, heavy ones 2000, the spring 60. Each step, what every rotor gives or takes at the new speed, less what spins it up, is summed up the transmission's spanning tree, and a jammed transmission's stopping torque is taken at the socket where its loop disagreed; whatever is over its rating wears by 1 a second for each multiple of the rating it is over by, so a jam's wear follows the momentum it stops. The wear is applied after the step: a shaft connection's `damage` grows until at 1 it is removed, a part's as from any damage. Not yet: drawing rotors other than the windmill turning, showing a shaft's wear.
- **Trains, trucks and mechas** are mostly prebuilt assemblies with limited customisation, not freely built like vessels and buildings. They may start on Jolt's built-in `WheeledVehicleController` drivetrain.

### Power (plan)

Players choose between cheap AC machines that need frequency kept in hand, steadier but dearer DC, and high-voltage DC lines between distant sites.

| Grid | Why pick it | Price |
|---|---|---|
| Local AC | Cheap generators, induction motors and transformers | Frequency drift, governors, synchronising |
| Local DC | Steady voltage, batteries, any shaft speed | Dearer machines and converters |
| High-voltage DC | Spans kilometres between sites | Converter stations at both ends; no machines on it |

- **Power standards** are data records: a voltage, AC or DC, and a phase count. Frequency is not part of a standard. Every power socket, cable and part module is built for one standard. A standard's reach limits the longest cable path within one grid, which bounds grouping. Only high-voltage DC standards reach kilometres, and no machine uses them.
- **A grid** is the parts connected by cables of one standard, or of AC standards joined by transformers. Cables have no capacity limit; generators, motors, transformers and converters have rated powers. On an AC grid a shortfall shows as falling frequency; on a DC grid as falling voltage.
- **Transmission loss.** Every cable kind has a resistance per metre. A machine draws as the fixed resistance that takes its rated power at its rated voltage; a source is a voltage behind an internal resistance (a generator's excitation times speed, a converter's or battery's store). A grid's node voltages then have exactly one solution, found by the [network solve](#network-solve-plan) per grid, redone when the layout or a machine's draw changes. Machines far down a thin cable see less voltage and get power as its square, so they slow and, outside their rated band, misbehave; the difference heats the cables. Thicker cables, a higher-voltage standard or a closer source fix it, and nothing burns from overload. AC is solved by voltage magnitude only, without reactance or phase angle, so frequency stays one lumped value. The solve runs in a fixed order so every machine gets the same result; the grid UI must show where voltage drops.
- **Grouping.** Every local grid lies within one `group_sim_tick`: parts joined by a cable of a short-reach standard are linked in [Grouping](#grouping). High-voltage DC lines never join groups.

**AC grids**

- **State:** one electrical speed ω, the grid frequency. Each synchronous machine is locked to ω by its pole count, and the shaft circuits behind them merge into the grid while connected. The grid's inertia is the sum of the locked shafts' inertias, each scaled by its speed ratio squared, and its rotational energy changes by power in minus power out.
- **Voltage.** Transformers' turn ratios equal the ratios of their standards' voltages, so voltages compare across the grid as per-unit values (actual over nominal), lowered toward machines by cable loss. A synchronous generator's voltage is its excitation, a setting or controller output, times its speed; an inverter's is its setpoint. Sources' voltages feed the loss solve each step rather than being integrated. Left alone, voltage tracks frequency and volts per hertz stays constant; raising excitation, or regulating voltage while frequency sags, raises volts per hertz.
- **Nothing holds a frequency by itself.** Governors set prime movers' throttle from frequency error, by droop or by a controller.
- **Inverters** act as virtual synchronous machines: a frequency setpoint, virtual inertia from their capacitor, and droop around the setpoint. A grid fed only by inverters settles near their setpoint while their capacitors hold charge.
- **Motors** pull with torque growing as volts per hertz squared. Above their rated volts per hertz their cores saturate and heat; below it torque is weak, induction motors slip more and their rotors heat.
- **Losing sync.** A synchronous machine stays locked while the torque that keeps it locked is below its pull-out torque, which grows with voltage. Beyond it the machine slips poles: it unlocks into its own shaft and takes damage, and a relay may open its breaker.
- **Induction motors** run their own shaft circuit below ω by a slip, with torque about proportional to slip up to a breakdown torque. Past it they stall, draw heavy current and heat. The coupling is too stiff to integrate, so each step solves a motor's slip for its load in closed form. **Induction generators** are the same machines driven above ω; they produce only while something else sets ω.
- **A grid with no inertia** has no frequency and delivers nothing.
- **Transformers** join two AC standards into one grid: one ω, the voltage scaled by their turn ratio, power passed unchanged. They hold no store. Their nameplate is a rated power and a rated volts per hertz; above it the core saturates and heats, so too much voltage or too low a frequency burns them. A core's size goes about as 1/frequency, which is why 400 Hz machines are compact and why they burn on a 50 Hz grid.
- **Rated bands.** Each machine is rated for a voltage and a frequency, each with a tolerance. Away from them efficiency falls; outside them damage accumulates, and overspeed damages prime movers. Motors and transformers care most about volts per hertz. Other machines, such as heaters, lights and rectifiers, have a narrow voltage band and a wider frequency band; a heater's output goes as voltage squared. Some machines come in compact 400 Hz versions.
- **Breakers.** Closing one merges two rotating systems like an inelastic collision: angular momentum is kept, so `ω = (J₁ω₁ + J₂ω₂) / (J₁ + J₂)`, and the lost `½ · J₁J₂ / (J₁ + J₂) · Δω²` becomes heat and damage in the machines. Only speed is tracked, not phase angle. Protective relays open breakers outside a frequency band.

**DC grids and converters**

- **Converters** (rectifiers, inverters, DC-DC converters) separate two grids and hold a capacitor of their rated power × D (below), far more than a real one. That is too little to replace batteries.
- **State:** the energy in a DC grid's capacitors and batteries. Its voltage, shown to players, follows from the capacitors' `½ · C · V²`, so a draining grid sags before it browns out.

**High-voltage DC links between groups**

- A link joins the converter stations on one high-voltage DC grid. Its flows at tick `t` are decided from each station's capacitor at tick `t − D`, the last circuit state at or before it: power runs from higher to lower voltage, capped by station ratings, less the line's resistive loss at that flow. Every station applies the same flows, so energy is conserved, and each reserves what it has committed to send.
- `D` is the maximum lag. A `group_sim_tick` advances at most `D` ticks past the groups it is linked to, so none needs another's present state: distant sites sprint on their own threads, and lockstep and sprinted runs agree.

### Network solve (plan)

Power grids, shafts and fluids each find their flows as the one natural solution of their network, from which come both their losses and the loads checked against ratings. There are no capacity limits on connections other than these ratings.

| Network | Unknowns | Loss | Limits |
|---|---|---|---|
| Power grid | Node voltages; current through each cable | Cable resistance by length, as heat | Machine ratings and voltage bands; cables have none |
| Shafts | Member speeds; torque at each gear, shaft and clutch | Drag by shaft length, joint angle and gearbox stage | Torque ratings: wear, then break |
| Fluids | Junction pressures; flow through each pipe | Pipe friction by length and diameter | Pressure ratings: leak, then burst |

- **One small dense solver** serves all three: a few hundred unknowns at most per network, solved by plain elimination in a fixed order, so every machine gets the same result. No library is needed. It runs when a network's layout, rules or loads change, and every step for networks that move, such as shafts and hydraulics.
- **Shafts and hydraulics** are one system, since positive-displacement machines couple them rigidly. Member speeds are integrated; each step solves for the torques and pressures that keep every rule, as constraint forces. Each shaft's compliance regularizes the solve, which gives loops their natural split and keeps the system solvable.
- **Power grids** are solved apart and coupled through motors and generators once per step.
- **Not Jolt.** Jolt's gear constraint couples angles between separate bodies, and its iterative solver handles light shafts on heavy vessels poorly. Jolt is kept for wheel contact.

## Gravity

Gravity is part of world generation. The field is the material density blurred, and gravity follows its gradient. The field is `environment_at` ([main.md](main.md#environment)).

- The blurred density is stored per LOD12 chunk on its 1024 m cell corners and sampled with a uniform cubic B-spline. Gravity is the exact gradient of a potential that is a function of the interpolated value, so it is conservative and long glides keep their energy.
- Chunks are generated on first use on the calling thread (about 0.3 s near a surface), cached process-wide and never evicted. Terraform edits do not change them.
- Jolt's global gravity stays zero. `group_sim_physics` apply the field to each uncarried body as a velocity change each `tick_game_physics`; glide (planned) integrates the same field with a symplectic method in steps chosen from state, in whole `tick_game`s.
- A carried actor feels the field through its carrier's acceleration and the vessel's local gravity instead, so artificial gravity stays free.
- Landed and docked vessels rest: they hold their pose relative to terrain or their dock and do not glide until disturbed.

## Wind

Built 2027-01-01. `wind_at` gives the wind's velocity at a position from the world seed and the generated terrain, so it is the same on every platform and nothing of it is saved or sent.

- **Gentle and steady.** High above the ground it blows at about 6 m/s, 20 % more or less between regions some kilometres across, always along the ground (perpendicular to gravity), and does not change with time. Near the ground it is slower: half at 1.5 m, four fifths at 6 m. Without gravity or air, and inside rock, there is none.
- **Caves are not told apart.** Any place outside the generated rock has wind, and digging does not change it.
- **What it pushes.** Drag, control surfaces and propeller engines work by the velocity through the air, so a vessel in flight drifts with the wind and turns into it ([flight.md](flight.md#drag)). Characters do not feel it.
- **Parked vessels are not pushed (decided 2027-01-01).** A vessel is parked while one of its bodies touches the ground or another fixed thing, while it is asleep or carried, and always if it has a foundation. Its rotors still turn in the wind, but what the wind pushes on them is dropped.
- **One rotor model.** A part with a `shaft_propeller` module is a propeller when its shaft drives it and a windmill when the air does. Its blades screw `pitch` metres ahead per radian; by how far they run ahead of the air, or behind it, they push and load the shaft, or are pushed and drive it, and their friction takes the rest. In still air this is `thrust_coefficient` and `torque_coefficient` times the speed squared. In moving air a propeller's thrust falls as the vessel speeds up, to nothing at `pitch` times its speed: about 3 m/s for the Shaft propeller at the 23 rad/s a cranked reduction gearbox gives it. The propeller engine is not such a part: its thrust falls in a straight line with its speed through the air ([flight.md](flight.md#built-so-far)).
- **Turning heads.** A rotor part with a `head_axis` turns its head about it to face the air coming at it, at once, so the angle follows from the wind and the vessel's motion and is never saved. Its `head_pieces` and `rotor_pieces` are only drawn: the solid shape stands still, so nothing collides with blades, and parts can be built where they sweep. Each client turns the blades by the speed it shows; the angle is its own.
- **Windmill.** A 5 m rotor on a 6 m tower, whose head turns to face the wind. The build hint shows the wind at the rotor. It gives 250 to 450 W in the usual wind.

## Scheduling

Each server tick:

1. Advance the head tick and apply commands. Commands target attended groups, already at the head.
2. Per attended `group_sim_physics`: follow the origin, apply thrust, update carriers, control walkers, apply carry, step Jolt. Run the due `tick_game_circuit` and `tick_game_logic`. One task per group.
3. Submit sprints for unattended `group_sim_tick`s whose lag reached a full sprint and whose horizon allows it, spread across frames.
4. Before stepping, merge groups that could touch this tick. At each `tick_game_grouping`, split groups that have drifted apart; see [Grouping](#grouping). With lag, envelopes (stretched for lag) replace the velocity bounds used there.
5. An actor leaving its envelope halts its sprint; neighbours are summoned and membership is recomputed at that tick.

Unattended `group_sim_tick`s have no Jolt world. Their vessels glide, and carried actors are held at their pose relative to the carrier. Attending summons the group to the head and rebuilds its Jolt world from actor state at a `tick_game_grouping`; releasing writes bodies back and destroys the world.

Immutable shapes are shared across worlds. Each world has its own temp allocator and single-threaded Jolt job system, so worlds step in parallel as runtime jobs on `thread_pool`, with the calling thread stepping the first group. Per-world body capacity should later be sized small and grown or pooled.

### Grouping

Each actor is a bounding sphere: a vessel's structure radius plus 2 m, or a walker's capsule. Two actors are linked when the gap between their spheres is less than a margin plus twice their relative speed over a horizon:

| Check | When | Margin | Horizon |
|---|---|---|---|
| Merge | Every tick, before stepping | 4 m | 1 tick |
| Split | Each `tick_game_grouping` (K = 20) | 32 m | K ticks |

K and both margins are world engine settings, defaulting to the values above; the split margin must exceed the merge margin.

An actor is also linked to its carrier and to the vessel whose seat it mans. Planned: parts joined by a cable of a short-reach power standard are linked too (see [Power](#power-plan)). The larger split margin keeps actors that drift slowly at the edge from merging and splitting repeatedly.

- Merge: linked groups join the one with the most actors, ties going to the lowest ID.
- Split: the connected components of a group become groups. The largest stays in the group; each other component gets a new group whose origin is its mean position and whose origin velocity is its mean velocity.
- Spawns join every group they would merge with, or start a new group at the spawn point.

Bodies move between worlds with their absolute pose and motion converted through double precision. Contacts are not carried over, so a merge or split costs one tick of Jolt warm starting at most. Actors cannot be closer than the merge margin while in different groups, so commands that need reach (seats, inventories) treat another group as out of reach.

### Pausing (plan)

Only groups where something ticks keep the world around them alive. Each group is in one of three states:

| State | When | Steps | Its collider reach is hard interest |
|---|---|---|---|
| Ticking | A member ticks | Yes | Yes |
| Passive | No member ticks, and a ticking group's collider reach covers one of its members | Yes | No |
| Paused | No member ticks, and no ticking group's collider reach covers it | No | No |

- **What ticks.** Each module reports whether it needs ticking now: an engine with throttle, a machine with work running, a battery charging. A structure ticks while any of its parts does. Characters always tick; projectiles tick until they hit or their flight time ends. Motion alone never ticks, so a dead hull drifting in vacuum pauses instead of holding its chunks forever. The answer is simulated state, decided at the authority and saved.
- **Passive groups** build their own colliders and step as usual, but never wake anything, so debris cannot keep its neighbours awake in a chain.
- **Pausing** releases the group's Jolt world and colliders and keeps only its members' poses and velocities, as a save does. Waking rebuilds the world as loading does, so pausing and waking share one path with saving and loading. Like a merge or split, it loses contacts and nothing else.
- **Waking** is checked every tick before stepping, like merges, so nothing reaches a paused body before it is back in a Jolt world. A paused group covered by a ticking group's collider reach resumes as passive, and merges as usual within the merge margin. Paused groups never move, so they are found by position and never checked against each other. Pausing is decided at each `tick_game_grouping`.
- **Splitting** produces them: walking away from a loose tree splits it into its own group, which pauses once no ticking group covers it.
- **Limit.** Loose trees and debris in paused groups share one world limit; past it, the oldest are removed. Only pausing counts toward it: saving and loading never remove anything ([natural_resources.md](natural_resources.md#planned)).
- **Saves** store paused groups like any other.

## Warp

- `warp_physics` is always allowed, at a small multiplier bounded by CPU.
- `warp_glide` is allowed when every attended vessel is quiescent: in free fall, landed or docked. Hovering or thrusting against gravity is not quiescent. Badly tuned controllers that never settle keep a vessel from being quiescent, so warp is refused rather than hiding them.
- `warp_glide` ends at the tick when an envelope approaches terrain or another actor, or when an actuator starts a mechanism; Jolt resumes at that tick boundary.
- In multiplayer, warp requires every player's vessels to qualify. A `group_sim_circuit` that keeps triggering slows warp for everyone, so the client should show which one.

## Phases

| Phase | Work | Done when |
|---|---|---|
| 0. Extract | Time as `tick_game`, one `group_sim_tick` with one `group_sim_physics`, state hashing | Done |
| 1. Carry | Moving origin, compartments and carriers, carry, `character_walker` with EVA, loose parts as one-part vessels | Smoke prototype done. Remaining: airlocks as compartments (needs phase 2 pressure), carry tuning |
| 2. Machine stratum | `group_sim_circuit`, implicit flow and heat, sensors, triggers, cadence, controllers | Same results at forced 1-cadence steps and at chosen steps, within tolerance |
| 3. Many tick groups | Per-group origin (removes the 32 km limit), `tick_game_grouping`, merge and split, parallel stepping, saved groups | Done: serial and parallel hashes equal in `headless-simulate`. Envelopes wait for phase 4. |
| G. Gravity | Field from world generation, per-body force | Field and force done. Remaining: free-fall paths match between Jolt and glide within tolerance, with phase 4 |
| A. Air | Density by altitude, buoyancy, drag, control-surface forces, terrain colliders; see [flight.md](flight.md) | The first airship lifts off, trims, turns and lands. Density and terrain colliders done |
| 4. Lag and warp | Attend and release, glide, sprints, summons, `warp_physics`, `warp_glide` | Lockstep and sprinted hashes equal |
| 5. Further strata | Logistics, AI, [gameplay colony jobs](gameplay_colony_jobs.md) and pathfinding | |

## Open questions

- Maximum lag (suggested 300) and maximum sprint (100).
- Controller cadence (suggested 10 Hz). Fixed once players tune controllers against it.
- Exactly what makes a `group_sim_tick` attended: player vessels and focus, plus which radius.
- Unattended actors whose envelopes meet: pass through (suggested) or become attended.
- Whether contacts should feed the carrier's acceleration (more accurate carry, but crew stop feeling impacts).
- Whether terrain edits update the field (at `tick_game_grouping`) or it stays as generated, when to evict environment chunks, and whether to generate them ahead of moving vessels on workers.
- How heat tracing is built: a heated pipe kind with its own power socket, a heater part beside the pipe, or a cable laid along it.
- The share of a component that clogs a pipe (proposed 2%), and how wide the thickening band is.

## Reserved words

Already used with other meanings; do not reuse in this design:

- Terrain: chunk, cell, region, world_partition, interest, root, junction
- Perf: zone, timeline, event
- Jolt: layer, island, step, phase, kinematic, active, sleep
- Tasks: `task_group` (suffix `_group`, outside the `group_` family)
- Rendering and UI: frame, snapshot, bubble, present, sample
- Other: world (`physics_world`, `terrain_world`, `world_anchor`), control (`control_until`, `player_game_control_mode`), clock (`std::chrono`), network (`src/network`), burst and catch-up (client frame loop), anchor, host

Client names using "tick" for non-simulation work should be renamed when touched: `client_session::tick_local`.
