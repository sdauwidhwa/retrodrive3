# Flight

Status: proposed. Only main thrust exists today (hold **W**, see
[main.md](main.md#building-and-piloting-a-vessel)). Turning and translation need actuator parts
that are not built yet.

A vessel has seven axes: main engines, pitch, yaw, roll, and three translations. One key
convention is supported from the start; the input system could do more, but one convention keeps
help, tutorials and muscle memory consistent.

## Keys

| Keys | Rotation mode (default) | Translation mode |
|---|---|---|
| W / S | Pitch nose down / up | Translate up / down |
| A / D | Yaw left / right | Translate left / right |
| Q / E | Roll left / right | Translate forward / back |
| Z / X | Main throttle up / down | Main throttle up / down |
| Toggle (key to be chosen) | Switch to translation | Switch to rotation |

- The main throttle is a set point: Z and X move it, and it stays when released. Cut and full keys
  may follow.
- The mouse does not steer. It orbits the camera as in other modes.
- Several main engines are allowed. Z and X drive all of them for now; later, engines of different
  kinds form groups with their own throttles, and Z and X drive the selected group.

## Assistance

Two assists, enabled separately. Players usually enable attitude hold first, then alignment.

- **Attitude hold.** The player designates a direction: the current heading, toward or away from
  a target, along or against velocity relative to a reference, or a picked point. The flight
  computer turns the vessel to it and holds it. Manual input on an axis overrides that axis while
  held.
- **Alignment.** The player designates an object. The flight computer translates to cancel the
  relative velocity, then approaches and holds an offset from it, as for docking. It works in the
  vessel's axes regardless of attitude hold.

## Authority

- Assists run on the server each physics tick, so they are deterministic and part of
  `hash_state`. Commands carry axis inputs, assist modes and designated targets.
- Torque comes from reaction wheels and attitude thrusters, translation from attitude thrusters.
  Demand is spread over whatever actuators the vessel has. A vessel without them cannot turn or
  translate, and the pilot UI shows the available authority per axis.

## Open questions

- The toggle key.
- Whether translation mode keeps Q / E for roll and moves forward / back elsewhere.
- Throttle rate while Z or X is held, and whether to add cut and full keys.
