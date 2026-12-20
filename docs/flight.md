# Flight

Status: design. Today a vessel flies in vacuum with main engines only, thrust held on a key (see
[keys.md](keys.md#piloting)).

Players start on land, in atmosphere. Vessels progress from crewed airships to wired high-altitude
craft to automated space vessels. Crew per tonnage falls along the way. That is the progression,
not better autopilots.

## Operating parts

The player commands the vessel as a whole. Real-time parts (engines, burners, valves, control
surfaces, later thrusters) are live or idle depending on whether they are operated:

| State | Live because | Follows |
|---|---|---|
| Operated | A character is on the part's own station | The vessel's commands |
| Operated by wire | A character is on a remote station wired to the part | The vessel's commands |
| Automated | A signal wire feeds it. No character. | The signal |
| Uncontrolled | Nothing | Its idle behaviour |

Each part kind has an idle behaviour: **hold** its last setting (parts following maintained
commands, such as throttles and valves), **return to neutral** (parts following momentary commands,
such as control surfaces), or **off** (burners).

Control wires and signal wires form separate, unconnected nets, both laid with the same cable
item.
- **Control wires** connect stations to the parts they operate.
- **Signal wires** carry binary or analog values from logic and sensors (the machine stratum in
  [simulation.md](simulation.md)), which players do not operate directly.

## Stations

- A station is where a character operates parts: on the part itself, or at a console wired to
  parts. Manning it makes those parts live; it does not take keys of its own.
- With a character in focus, the player walks to a station and gets on, like sitting in a chair.
  When focus moves elsewhere, the character stays on the station.
- With the crew stationed, the player focuses the vessel and commands it as a whole: pitch, yaw,
  roll, throttle, buoyancy. Every operated part follows those commands; unmanned parts stay idle,
  so an undermanned vessel responds weakly or not at all on some axes.
- How a part answers each command follows from its kind and placement: a rudder at the stern
  yaws, an elevator pitches, a burner trims buoyancy. It is computed from the layout and cannot be
  edited. A different answer, such as differential thrust for steering or split rudders used as
  air brakes, is built with signal wires.
- A single character can fly a vessel by moving between stations, keeping each part live only
  while on its station. The pain of a low-tech, undermanned vessel is intended.
- Later, [jobs](jobs.md) send characters to stations and relieve them for other work or for
  biological needs.

## Vessel commands

| Kind | Behaviour | Commands |
|---|---|---|
| Momentary | Fast; acts while the key is held and falls back to zero on release | Pitch, yaw, roll, translation |
| Maintained | Slow; stays where it was set, like a lever | Throttle, buoyancy |

When no player focuses the vessel, momentary commands are zero and maintained commands keep their
last values, so a trimmed airship keeps cruising straight.

## Tiers

| Tier | Lift and push | Steering | Operation |
|---|---|---|---|
| Airship | Lifting gas envelopes, heated to trim buoyancy; propeller engines | Rudders and elevators, which need airspeed | A character per station |
| High-altitude | Bigger pressurized hull; anti-gravity begins to replace gas | Thrust vectoring and control surfaces | Control wires: fewer crew per tonnage |
| Space | Thrusters, anti-gravity | Thrusters, reaction wheels | Automation through signal wires |

- **Assistance is automation.** Attitude hold, rate damping and alignment for docking are
  controllers on signal wires. Players build them, or install them as parts. No assistance comes
  built in.
- **Reaction wheels** exchange angular momentum with the hull and never create it. Holding a key
  spins a wheel up and the hull turns. Releasing it spins the wheel down, and the hull returns to
  the rotation it had before. The result is a change of orientation, not a lasting rate. Wheels
  saturate, resist turning on other axes like gyroscopes, and cannot remove spin from outside
  (collisions, off-centre thrust); thrusters must. Each vessel keeps one wheel momentum vector,
  saved and hashed.

## Physics needed

- Air: density by altitude; buoyancy from envelope volume and gas temperature; drag. Control
  surfaces produce force growing with the square of airspeed, and propeller thrust falls with
  density. Wind comes later.
- Gas temperature per envelope, simple until the machine stratum handles heat.

## Built so far

- Hull sections, bulkheads, port covers, propeller engines, control surfaces, burners and gas
  envelopes, with the Parts panel and mount snapping; see [main.md](main.md#building-and-piloting-a-vessel).
- Stations on the propeller engine, control surface and burner. Getting on and off, one character
  per station, release when pushed away, saved with the world.
- Propeller engines push only while manned, scaled by air density, and still follow the old pilot
  throttle (hold W), not vessel commands. The rocket engine needs no operator.
- Gravity, pressure, temperature and air density from the blurred terrain
  ([main.md](main.md#environment)). Gravity pulls uncarried vessels and terrain colliders let them
  land ([main.md](main.md#gravity-and-orientation)); nothing applies buoyancy, drag or
  control-surface forces yet, so an airship falls.

## First slice

A small airship: an envelope with a burner, a propeller engine, a rudder and an elevator, and a
station on each operated part. No wires. One character can fly it by moving between stations;
more characters make it easier.

## Open questions

- Altitude means besides heating: ballast, venting gas.
- Which source wins when a part has both a control wire and a signal wire.
- Whether an operated part keeps the vessel's last command when its operator leaves, or applies
  its idle behaviour at once (suggested: idle behaviour).
- Controller rate in space: the 10 Hz cadence suits airships; fast craft may need flight
  controllers every physics tick.
