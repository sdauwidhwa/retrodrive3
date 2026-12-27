# Pipes, cables and shafts

How players connect part modules inside a vessel or between buildings, with pipes, cables and shafts. Connections inside one vessel are implemented: sockets, the building rules, laying them from the Build window, physics, saves and the wire. Nothing flows through them yet ([simulation.md](simulation.md#machine-stratum)); buildings, docking ports and power lines between them are planned.

## Model

- **Connection kinds** are data records in `connections.json`: a pipe, a cable or a shaft, its Build window category, its radius, maximum length, mass per metre and look; a pipe's or cable's minimum bend radius, a cable's power standard and a shaft's largest joint angle. The vanilla kinds are a small and a large pipe, low-voltage DC, AC and high-voltage DC cables, and a light and a heavy shaft.
- **Sockets come first.** A part record lists its sockets. Each socket has a position and an outward direction in part coordinates, a connection kind, and optionally the part module port it serves, such as an engine's `combustible_inlet`. Gearbox ports are checked against their sockets; other ports wait for their modules. A part's sockets of one kind without a port are joined inside it, so such a part passes connections through.
- **Then the connection.** A player chooses a connection kind in the Build window, like a part, and picks two of its free sockets; the game lays the connection between them. A pipe's or cable's path is a cubic Bézier curve leaving each socket along its direction, with handles half the distance between the sockets. The player never draws the path; to change a route, they remove the connection and lay it again.
- **Extra turns need parts.** Where one curve can't reach, the player places a junction: an ordinary part with sockets on several faces, which also splits a run. The vanilla fittings are small and large pipe junctions, a cable junction box, a utility pass-through and a small tank. Valves, pumps and switches will be parts with sockets and a module.
- **Through walls.** A connection can't pass through a hull. Crossing one takes the utility pass-through, which closes a hull port and has a socket of every kind on each side.
- **Shafts** are rigid; see [Shafts](#shafts).
- **One connection per socket.**

## Building rules

A connection is refused, and the preview shows the offending stretch in red, when:

- a pipe's or cable's curve bends tighter than its kind's minimum radius;
- it is longer than its kind's maximum length;
- a shaft's joint bends more than its kind allows;
- it would make a power grid's longest cable path exceed its standard's reach;
- it isn't clear: the tube swept along the curve, with its kind's radius plus 1 cm, overlaps a part's convex pieces or another connection. Only a short stretch at each end is exempt, from its own socket's part and from other connections at that part.

A part can't be welded where it would overlap a connection. The rules are one function, `check_connection` in `gameplay/structure.hpp`, used by the preview and by the server.

## Shafts

- **Path.** A shaft between sockets facing each other on one line, within about half a degree, runs straight. Otherwise a universal joint sits out from each socket along its direction, four shaft radii away, and the shaft runs straight between the joints. Each joint's angle must stay within its kind's limit (30° light, 20° heavy). Sockets facing the same way, or too far off line, need a gearbox.
- **Gearboxes** are parts with a `gearbox` module listing ports and their speeds relative to each other; a negative speed turns the other way. Each port names one shaft socket of the part. The vanilla gearboxes turn a corner, reduce speed 3:1, split one shaft into two, and step a heavy shaft up to a light one at four times its speed. A part's port-less shaft sockets of one kind turn together at one speed, like the pass-through's.
- **Loops are allowed.** Only speeds are tracked, never angles, so a loop is fine while its gear ratios multiply to one around it; otherwise it jams ([simulation.md](simulation.md#shafts-and-wheels-plan)).
- **Planned:** shafts, joints and gearbox stages lose power as drag, and each shaft kind and gearbox has a rated torque beyond which it wears and breaks; see [simulation.md](simulation.md#shafts-and-wheels-plan). Joints wear faster the steeper they bend. Engines, propellers and wheels will get shaft sockets with the machine stratum; for now the core drill has a drive socket that does nothing yet.

## Scope

- **Within one rigid whole.** Both sockets belong to parts that never move against each other: one vessel, welded parts included, or buildings and poles fixed to the terrain. A connection moves rigidly with them, so clearance is checked once, when it is built.
- **Power lines** join buildings and terrain-anchored poles over kilometres on high-voltage DC standards; see [simulation.md](simulation.md#power-plan).
- **Between vessels**, or between a vessel and a building, only through docking ports.

## Physical presence

- **Mass.** Every connection adds mass by length to the vessel.
- **Pipes and shafts are solid.** They join the vessel's collision shape as a chain of capsules, so characters and crates step over or around them.
- **Cables don't collide** with characters or crates, so thin geometry doesn't snag movement. They still keep clearance when built. Their mass is added to the vessel's without moving its centre of mass, which is close enough for light cables.

## State

- **Vessel layout.** Connections are part of a vessel's layout: two socket ends, each a part ID and a socket index. The kind and the curve follow from the sockets, so they aren't stored. A vessel holds as many connections as the world's limit allows, 256 by default; a world loaded with a lower limit keeps the connections it has.
- **Validation.** Saves and the wire carry connections with the layout. Every layout is checked for existing, matching, unshared sockets; loading a save also checks the building rules.
- **Commands.** `connect_sockets_command` lays a connection and `disconnect_socket_command` removes the one holding a socket. Both change the layout revision.
- **Removing a part** removes its connections.

## Toward simulation

The sockets, connections and module ports form the graph a `group_sim_circuit` is built from ([simulation.md](simulation.md)):
- a pipe becomes a conduit whose length and diameter set its flow resistance; it holds no fluid, so flow crosses it within a step, but its wall exchanges heat with what passes and it clogs when that freezes ([simulation.md](simulation.md#fluids-plan));
- a power cable joins its standard's grid with its resistance by length; see [simulation.md](simulation.md#power-plan);
- a shaft joins a shaft circuit, adding its inertia and drag;
- a signal cable carries signal.

## Open questions

- **Signal cables:** whether signal has its own cable types or rides on power cables.
- **Long lines:** whether overland power lines sag between poles; cables inside a vessel follow the same curve as pipes.
- **Moving with parts:** whether connections follow parts that move relative to the vessel, such as hinges and rotors.
