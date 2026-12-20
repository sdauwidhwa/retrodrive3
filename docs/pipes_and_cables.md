# Pipes and cables

How players connect part modules inside a vessel. This is a plan; none of it exists yet. It starts after parts move into data ([game_data.md](game_data.md), step 1), so sockets are written once, as data.

## Model

- **Sockets come first.** A part record lists its sockets. Each socket has a position, an outward direction and an up direction in part coordinates, a kind (a pipe size or a cable type), and optionally the part module port it serves, such as a converter's combustible inlet. A socket without a port only passes a connection through.
- **Then the connection.** A player picks two free sockets of the same kind and the game lays a pipe or cable between them. The path leaves each socket along its direction as one smooth curve. The player never draws the path.
- **Extra turns need parts.** Where one curve can't reach, the player places a pole, a connector or a junction: ordinary parts with two or more sockets. A junction with three or more sockets splits a run. Valves, pumps and switches are parts with sockets and a module.
- **Through walls.** A connection can't pass through a hull. Crossing one takes a pass-through fitting, a part with a socket on each side.
- **One connection per socket.**

## Building rules

A connection is refused, and the preview shows the offending stretch in red, when:

- its curve bends tighter than its kind's minimum radius;
- it is longer than its kind's maximum length;
- it isn't clear: the tube swept along the curve, with its kind's radius plus a margin, overlaps a part's convex pieces or another connection. Only the short stretch at each end inside its own socket's part is exempt.

## Scope

- **Within one vessel.** Both sockets belong to the same vessel, welded parts included. A connection moves rigidly with the vessel, so clearance is checked once, when it is built.
- **Later:** links between vessels, or to the ground, through docking and coupling parts.

## Physical presence

- **Mass.** Both pipes and cables add mass by length to the vessel.
- **Pipes are solid.** They join the vessel's collision shape, so characters and crates step over or around them.
- **Cables don't collide** with characters or crates, so thin geometry doesn't snag movement. They still keep clearance when built.

## State

- **Vessel layout.** Connections are part of a vessel's layout: two socket ends (part and socket index) and a kind. The curve follows from the sockets, so it isn't stored.
- **Validation.** Saves and the wire carry connections with the layout. Loading checks the same building rules.
- **Removing a part** removes its connections.

## Toward simulation

The sockets, connections and module ports form the graph a `group_sim_circuit` is built from ([simulation.md](simulation.md)):
- a pipe becomes a conduit whose length and diameter set its volume and flow resistance;
- a cable carries power or signal.

## Open questions

- **Pipe sizes:** how many, with their radii and bend limits.
- **Cable types:** whether power and signal are separate cable types.
- **Cable shape:** whether cables sag between poles or follow the same curve as pipes.
- **Moving with parts:** whether connections follow parts that move relative to the vessel, such as hinges and rotors.
