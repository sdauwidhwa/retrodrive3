# Flight

Status: partly built; see [Built so far](#built-so-far).

Players start on land, in atmosphere. Vessels progress from crewed airships to wired high-altitude craft to automated space vessels. Crew per tonnage falls along the way. That is the progression, not better autopilots.

## Operating parts

The character at the vessel's helm commands it as a whole. Real-time parts (engines, burners, valves, control surfaces, later thrusters) are live or idle depending on whether they are operated:

| State | Live because | Follows |
|---|---|---|
| Operated | A character is on one of the part's own seats | The vessel's commands, or its seat's inputs |
| Operated by wire | A character is on a seat of a console wired to the part | The vessel's commands |
| Automated | A signal wire feeds it. No character. | The signal |
| Uncontrolled | Nothing | Its idle behaviour |

Each part kind has an idle behaviour: **hold** its last setting (parts following maintained commands, such as throttles and valves), **return to neutral** (parts following momentary commands, such as control surfaces), or **off** (burners).

Control wires and signal wires form separate, unconnected nets, both laid with the same cable item.
- **Control wires** connect consoles to the parts they operate.
- **Signal wires** carry binary or analog values from logic and sensors (the machine stratum in [simulation.md](simulation.md)), which players do not operate directly.

## Seats

- A seat is where one character operates parts: on the part itself, or at a console wired to parts. A part may have several seats, such as a gunner's and a loader's on an autocannon. Manning a seat makes its part live.
- **Seat kinds** are game data records (`seat_kinds.json`). A part's `seat` module lists its seats, each with a handle and a seat kind. The kind gives the seat's name, and later the character's pose and the seat's inputs.
- **What the engine knows.** A seated character holds one seat: which vessel, which part and which of the part's seats, whose kind follows from the part. Every seat puts the character in the same Seated action state ([character_action_state_machine.md](character_action_state_machine.md)); clients pose it by the seat's kind.
- **Manned.** A seat is manned while its character is in an action state with the `operate_seat` behaviour, so the action states decide, not the claim alone.
- **Inputs (built).** A seat kind names up to 4 axes and 4 buttons, such as traverse, elevate and fire. While seated, the player's keys feed them through generic rebindable seat slots (seat axis 1 to 4, seat button 1 to 4; [key_bindings.md](key_bindings.md#seat)), and the HUD labels each slot with the kind's name and hides the slots it doesn't name. The values travel in the character's control command and lapse with it, as its movement does: hashed, not saved. So a seat's own inputs work only while a player focuses the character on it, until gameplay colony jobs can work it.
- **Behaviours.** A seat kind lists behaviours built into the engine, which run while the seat is operated: `turn_hinge` turns its part's hinge target with one of the kind's axes at a rate from the record (the Hinge lever's Turn, 30° a second). `command_vessel` sets the [vessel commands](#vessel-commands) (the Helm). Every operated seat also makes its part follow the vessel's commands.
- **A small vanilla set, then signals.** Vanilla keeps to a few built-in behaviours. In the mid-late game, a seat that only takes its inputs and forwards them to the signal network (a `forward_to_signals` behaviour, each axis and button onto a signal wire) combines with seatless machines driven by signals: the player wires what each input does, and building that is the gameplay. Script hooks on seats ([game_data.md](game_data.md#scripts-built)) come later, if at all.
- With a character in focus, the player walks to a seat and gets on, like sitting in a chair. When focus moves elsewhere, the character stays on the seat.
- With the crew seated, the player focuses the vessel and commands it as a whole: pitch, yaw, roll, throttle, buoyancy. Every operated part follows those commands; unmanned parts stay idle, so an undermanned vessel responds weakly or not at all on some axes.
- How a part answers each command follows from its kind and placement: a rudder at the stern yaws, an elevator pitches, a burner trims buoyancy. It is computed from the layout and cannot be edited. A different answer, such as differential thrust for steering or split rudders used as air brakes, is built with signal wires.
- A single character can fly a vessel by moving between seats, keeping each part live only while on its seat. The pain of a low-tech, undermanned vessel is intended.
- Later, [gameplay colony jobs](gameplay_colony_jobs.md) send characters to seats and relieve them for other work or for biological needs.

## Vessel commands

| Kind | Behaviour | Commands |
|---|---|---|
| Momentary | Fast; acts while the key is held and falls back to zero on release | Pitch, yaw, roll, translation |
| Maintained | Slow; stays where it was set, like a lever | Throttle, buoyancy |

- **Built: from a helm.** Commands come only from a seat whose kind has the `command_vessel` behaviour, the Helm. It maps the kind's axes to commands; momentary ones take the axis each tick it is operated, maintained ones move by it at `maintained_per_second` from 0 to 1. Several helms add up. Nothing else sets commands: no direct piloting and no central control without a character, as with the [object inspector](roadmap.md#object-inspector).
- The commands are kept on the vessel, saved and hashed; the forces of the next tick read them. When no player works the helm, momentary commands are zero and maintained commands keep their last values, so a trimmed airship keeps cruising straight. Signs: positive pitch raises the nose, positive yaw turns right, in the frame of the vessel's first part, whose forward is −z.
- The crew on the other seats stands for orders passed by voice or an engine-order telegraph; control wires replace them in later tiers.
- Translation commands come with thrusters in the space tier.

## Tiers

| Tier | Lift and push | Steering | Operation |
|---|---|---|---|
| Airship | Lifting gas envelopes, heated to trim buoyancy; propeller engines | Rudders and elevators, which need airspeed | A character per seat |
| High-altitude | Bigger pressurized hull; anti-gravity begins to replace gas | Thrust vectoring and control surfaces | Control wires: fewer crew per tonnage |
| Space | Thrusters, anti-gravity | Thrusters, reaction wheels | Automation through signal wires |

- **Assistance is automation.** Attitude hold, rate damping and alignment for docking are controllers on signal wires. Players build them, or install them as parts. No assistance comes built in.
- **Reaction wheels** exchange angular momentum with the hull and never create it. Holding a key spins a wheel up and the hull turns. Releasing it spins the wheel down, and the hull returns to the rotation it had before. The result is a change of orientation, not a lasting rate. Wheels saturate, resist turning on other axes like gyroscopes, and cannot remove spin from outside (collisions, off-centre thrust); thrusters must. Each vessel keeps one wheel momentum vector, saved and hashed.

## Buoyancy

Built. A part with a `lifting_gas_envelope` module holds a gas; one with a `burner` module heats it.

- **One gas temperature per vessel**, shared by all its envelopes, saved, hashed and sent with the vessel. It is 0 until a burner first heats the gas, meaning the gas is at the air's temperature, and returns to 0 once it has cooled back.
- **Heating.** Each manned burner adds its `heat_power` times the buoyancy command. The gas loses heat toward the air with each envelope's `cooling_seconds` time constant and never passes the lowest `maximum_temperature`. Its heat capacity follows its density at that temperature and the `gas_specific_heat`.
- **Lift**, at each envelope's centroid against gravity: `lift_multiplier` × volume × (air density − gas density) × gravity, the gas density from the air's pressure, the gas's molar mass and its temperature. The volume is the part's convex pieces'. Hot air with the air's molar mass lifts nothing at the air's temperature.
- **The multiplier favours the player.** Hot air lifts about a quarter of a kilogram per cubic metre, too little for a hull of welded parts; the vanilla gas envelope sets 60. It is game data, so a data patch can make lift physical (1) or easier.
- The vanilla envelope holds 461 m³ of hot air (0.02897 kg/mol, 1005 J/(kg·K)), cooling over 120 s, at most 400 K; the burner gives 600 kW. On the test airship of 3220 kg in air of 323 K the envelope carries it at about 375 K, which the burner reaches in under a minute.
- Until pipes carry hot gas (R9), a burner heats every envelope of its vessel at once, wherever it is.

## Drag

Built. Every part with a `drag_coefficient` above 0 drags at the centre of its bounding box: −½ × air density × coefficient × area × |u| × u, where u is that point's velocity through the air, from its body's velocity and spin less the [wind](simulation.md#wind) unless the vessel is parked, and the area is what the bounding box shows the airflow (its three faces' areas weighted by the flow's direction in the part's axes). Applied per part, it also damps spin and makes tails weathervane, without a separate angular term.

- Parts inside a hull drag too, and parts behind others are not shielded; both are simplifications until a vessel's outer surface is known.
- Vanilla coefficients: 1 for most parts, 0.6 for the propeller engine, 0.3 for the gas envelope, and 0 for the control surface, whose plate pushes instead ([Control surfaces](#control-surfaces)).
- The test airship coasting from 15 m/s slows to about 6 m/s in 10 s, its spin nearly gone; with both propellers manned it nears 9.4 m/s through the air, nose a few degrees down because its thrust sits below the envelope's drag.

## Control surfaces

Built. A part with a `control_surface` module is a flat plate at its `center`, facing its `normal`, turning about its `hinge_axis`. The airflow pushes it along its normal by −½ × air density × `normal_force_coefficient` × `area` × |u| × (u · normal), u being the plate's velocity through the air; a plate edge-on to the flow feels nothing, one across it brakes.

- **Manned, it follows the helm.** Turned by its `maximum_deflection` times a command, it answers the one of pitch, yaw and roll that its placement turns the vessel by most in forward flight, found by trying both deflections. A ceiling plate becomes a rudder, a side plate an elevator, without the builder naming them. Several surfaces on one command add up.
- **Unmanned, it stays straight**, so fins still steady the vessel and damp its spin.
- **The coefficient favours the player.** A flat plate's is about 2; the vanilla control surface sets 12 (1.8 m², 25°), as game data a data patch can change. At 10 m/s, after 3 s, the test airship yaws at about 0.07 rad/s with its rudder, and pitches about 0.06 rad/s further nose up with one elevator than hands off.
- The test airship's envelope rests on its rudder, which stands taller than the burner.

## Physics needed

- Air: density by altitude (built); buoyancy from envelope volume and gas temperature (built, [Buoyancy](#buoyancy)); drag (built, [Drag](#drag)); control surfaces produce force growing with the square of airspeed (built, [Control surfaces](#control-surfaces)), and propeller thrust falls with density (built); wind ([simulation.md](simulation.md#wind), built).
- Gas temperature per vessel until the machine stratum handles heat (built).

## Built so far

- Hull sections, bulkheads, port covers, propeller engines, control surfaces, burners and gas envelopes, with the Build window and mount snapping; see [main.md](main.md#building-and-piloting-a-vessel).
- Seats on the propeller engine, control surface and burner. Getting on and off, one character per seat, release when pushed away, saved with the world.
- Seat kinds (Lever, Hinge lever), several seats per part, and the one Seated action state; a seat is manned and carries its character only while that state operates it, from the tick after the character takes it. Seat inputs on generic slots, and the `turn_hinge` behaviour driving the hinged corridor's Hinge lever. Forwarding seat inputs to signals waits for the signal network.
- The Helm: a character on it sets the vessel commands with its seat keys; direct piloting is gone. Propeller engines push along their shaft only while manned, scaled by the throttle and air density, and less with speed through the air along the thrust, to none at the record's `zero_thrust_airspeed` (25 m/s). The rocket engine follows the throttle without an operator; it stays as an off-tier test part until the space tier.
- Gravity, pressure, temperature and air density from the blurred terrain ([main.md](main.md#environment)). Gravity pulls uncarried vessels and terrain colliders let them land ([main.md](main.md#gravity-and-orientation)); lifting gas envelopes and burners give buoyancy ([Buoyancy](#buoyancy)), every part drags ([Drag](#drag)) and manned control surfaces steer ([Control surfaces](#control-surfaces)).

## First slice

A small airship: an envelope with a burner, a propeller engine, a rudder and an elevator, and a seat on each operated part. No wires. One character can fly it by moving between seats; more characters make it easier.

## Open questions

- Altitude means besides heating: ballast, venting gas.
- Which source wins when a part has both a control wire and a signal wire.
- Whether an operated part keeps the vessel's last command when its operator leaves, or applies its idle behaviour at once (suggested: idle behaviour).
- Controller rate in space: the 10 Hz cadence suits airships; fast craft may need flight controllers every physics tick.
