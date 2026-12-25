# Construction

Status: design only. Today construction is free: welding creates a part from nothing and removing one destroys it (see [main.md](main.md#building-and-piloting-a-vessel)).

Construction is how parts join and leave structures: vessels now, buildings later ([furniture.md](furniture.md#order-of-work), step 7).

## Terms

| Term | Meaning |
|---|---|
| assembled part | A whole part that is not in a structure: stored in a gameplay container big enough, or loose |
| welding | Attaching an assembled part to a structure |
| building in place | Running a construction recipe at the site; its part appears welded |
| dismantling | Taking a part apart in place, by recipe ([Open questions](#open-questions)) |
| detaching | Removing a part whole, as an assembled part |
| material sources | The acting character's inventories and gameplay containers within its reach |

## Adding a part

There are two ways, and both end with the same weld, checked by today's rules: contact, clearance, the part limit.

- **Welding an assembled part.** The part comes from the material sources, or is a loose part within reach. It keeps its identity, contents and condition, as furniture does ([furniture.md](furniture.md#one-object-four-forms)).
- **Building in place.** A construction recipe runs at the site. Its inputs come from the material sources and its primary output is the part ([crafting.md](crafting.md#recipes)). It needs the recipe's crafting environment at the site, so a part a 3D printer makes can be built in build mode only where printing arms point at the site.

## Removing a part

Two build mode toggles decide what removing does. The player sets them, and they apply to every removal until changed.

- **Dismantle or detach.**
  - Dismantling takes the part apart in place. What it yields goes to the material sources.
  - Detaching keeps the part whole, as an assembled part, and stores it in a gameplay container within reach that has room for it.
- **Detached parts may fall loose.** When this is off, a detach is refused if no gameplay container in reach has room. When it is on, the part becomes a loose object instead ([furniture.md](furniture.md#one-object-four-forms)), at its pose and with its structure's velocity.

Rules carried over from [furniture.md](furniture.md#storage):
- Dismantling a part that holds items is refused.
- Detaching keeps the part's contents.
- Removing a part that other parts hang from splits the vessel, as today.

## Assembled parts

- **Any part can be stored** in a gameplay container big enough. Its stack names the part kind, and its volume and mass come from the part record.
- **Folding is a property of the record**, not of furniture: a part or item record may have a folded form with a smaller volume. Today's container item rule stays: only an empty container folds.
- **Any part can be loose.** The loose object that replaces the cargo crate covers every part kind, not just furniture ([furniture.md](furniture.md#one-object-four-forms)).

## Timing

Welding, building in place, dismantling and detaching are instant once their inputs and room are found. Construction time, half-built parts and characters doing the work come with the character action state machine and gameplay colony jobs (roadmap R13, [gameplay_colony_jobs.md](gameplay_colony_jobs.md)).

## Parametric parts (plan)

- **Parameters.** A part record may name a shape generator and list parameters, each with a name, a unit, a minimum and a maximum. A part in a structure stores one float per parameter, finite and in range, with −0 stored as 0. A record without a generator has the fixed shape written in its data, as every part has today.
- **Generators** are WebAssembly modules ([game_data.md](game_data.md#kinds-of-script)): a pure function from parameters to convex pieces, mounts and sockets. The authority, replicas and the editor all run them, and results are cached by part kind and parameters. WebAssembly brings its own maths, so a shape is the same on every machine. Output is checked like a compiled part record; a part whose generator fails or traps is refused.
- **Figures follow geometry:** mass is density times generated volume, and module figures such as a tank's capacity come from the shape ([Building fairly](#building-fairly-plan)).
- **Fitting between two mounts.** To place a parametric part between two mounts, the client searches for parameters whose generated ends meet both: Levenberg–Marquardt with finite differences, from a few starting guesses, over each choice of which end meets which mount and of the quarter-turn roll. The preview shows the closest fit in red when an end misses by more than the weld tolerance. The command carries the parameters, and the authority checks both ends with one run of the generator, so the search never runs on the authority. Modders write only the generator, never its inverse. A generator reaches only as many alignments as its parameters allow: one angle and two lengths join only mounts in a common plane.

## Joints (plan)

- **Bodies.** A vessel is one or more rigid bodies, each a structure rigid group with its own pose and velocities, joined into a tree by joints.
- **Joints.** A joint ties a part with a joint module in one body to its mate in the other and becomes a Jolt constraint. Its limits are where the two parts' pieces would touch, so they follow from geometry: a bellows is two nested shells that slide past each other, with a turntable floor.
- **Connections** stay within one body. Across a joint they pass through the sockets of the joint parts, as through a pass-through.
- **Saves** keep each constraint's accumulated impulses, so a reload continues exactly.
- **Carriers.** A character or crate is carried by the body it stands on.

## Building fairly (plan)

A player who builds as an engineer would must never lose to one who exploits the rules; rewarding what breaks immersion punishes seeking it.

- **Figures follow geometry.** A part's mass, capacity and every other gameplay figure follow from its shape. None can be set apart from it, so stretching a tank stretches its capacity and its mass together.
- **Bounded parameters.** A part record whose shape has parameters bounds each of them, so no part is vanishingly small or absurdly large.
- **No overlap.** Parts and connections can't overlap, as today.
- **Keep-clear volumes.** A part record may declare space that other parts must leave empty, checked at welding like overlap:
  - a station's operator space, larger than its collider;
  - a door's swing;
  - an engine's exhaust, which must clear its own vessel, even when aimed at a door wide enough. Later, engines also cast their exhaust each tick and push what it hits, which covers parts that move into it.
- **Simulation before rules.** Where the simulation decides an outcome, no building rule is added. An intake inside a compartment draws the compartment's air once compartments have air, for better or worse.

## Order of work

These steps are not on the [roadmap](roadmap.md) yet.

1. **Recipes and crafting environments** ([crafting.md](crafting.md)).
2. **Building in place and dismantling** from the material sources.
3. **Assembled parts in storage**: the part stack, folded part forms, welding from storage, and detaching into storage. This needs part storage (R5).
4. **Loose parts**: detaching into the world, and welding a loose part. This needs loose objects (R14).

## Open questions

- **What dismantling yields when a part has several recipes.** One option is that a part remembers the recipe that built it and dismantling returns that recipe's inputs. Another is that each part record names a dismantling recipe.
- **Whether free construction stays** as a world setting for creative play and tests.
- **Who may dismantle or detach** parts of someone else's vessel or building ([roadmap.md](roadmap.md#factions)).
