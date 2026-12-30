# Construction

Status: design only, except the corridors of [Parametric parts](#parametric-parts), the bodies and hinges of [Joints](#joints), [Starting vessels and buildings](#starting-vessels-and-buildings) and [Building from materials](#building-from-materials). Removing a part still destroys it, whatever it took.

Construction is how parts join and leave structures: vessels now, buildings later ([furniture.md](furniture.md#order-of-work), step 7).

## Terms

| Term | Meaning |
|---|---|
| assembled part | A whole part that is not in a structure: stored in a gameplay container big enough, or loose as a one-part vessel |
| welding | Attaching an assembled part to a structure |
| building in place | Running a construction recipe at the site; its part appears welded |
| dismantling | Taking a part apart in place, by recipe ([Open questions](#open-questions)) |
| detaching | Removing a part whole, as an assembled part |
| material sources | The acting character's inventories and gameplay containers within its reach |

## Adding a part

There are two ways, and both end with the same weld, checked by today's rules: contact, clearance, the part limit.

- **Welding an assembled part.** The part comes from the material sources, or is a loose part within reach. It keeps its identity, contents and condition, as furniture does ([furniture.md](furniture.md#one-object-four-forms)).
- **Building in place.** A construction recipe runs at the site. Its inputs come from the material sources and its primary output is the part ([crafting.md](crafting.md#recipes)). It needs the recipe's crafting environment at the site, so a part a 3D printer makes can be built in build mode only where printing arms point at the site.

## Building from materials

Built: adding a part without its crafting environment, and removing without dismantling or detaching.

- **Free construction** is a world rule (`wz_free_construction` in `world_game_rules`), off by default and changeable whenever the world loads. While it is on, placing a part takes nothing, as before. The headless checks that build turn it on.
- **The builder.** Placing a part, as a new vessel's first part or welded onto one, is paid for by the player's character nearest to the part's position within its build reach (`build_reach` on the character record, 10 m). With none that close, it is refused (`no_builder_in_reach`).
- **Material sources** are the builder's inventories, then parts with storage within its inventory reach, as for crafting ([crafting.md](crafting.md#built)).
- **A stored part first.** If the material sources hold the part assembled, as an item, one is taken and placed: a crafted small crate becomes a loose one-part vessel, or welds onto a vessel, with whatever it holds. A stored part with storage is a container item, and the first one found, depth first, is taken.
- **Otherwise a recipe.** Building in place runs the first recipe, in catalog order, that makes the part and whose inputs the material sources hold. The part is the primary output; whatever else the recipe makes goes to the material sources, all or nothing. Nothing holding enough is `missing_materials`, no recipe for the part `no_construction_recipe`.
- **Parametric parts** can be a recipe's single output, built in place only: no item holds their parameters, so crafting such a recipe is refused (`built_in_place_only`) and the inventory window says so. Its input counts are for the part at its smallest parameters and grow with the part's mass, rounded up: a 3 m straight corridor takes 60 shards where 1 m takes 20.
- **The crafting environment is not checked** when building in place yet: what services building needs is left blank for now.
- **The build hint** shows, below the placement hint, what placing the previewed part will take: the stored part, or the recipe's scaled inputs and what the builder lacks.
- **Vanilla** has a construction recipe for every part, made of white metal shards, wood sticks, plant fiber or stone; the counts are placeholders, not mass balanced.

## Removing a part

Two build mode toggles decide what removing does. The player sets them, and they apply to every removal until changed.

- **Dismantle or detach.**
  - Dismantling takes the part apart in place. What it yields goes to the material sources.
  - Detaching keeps the part whole, as an assembled part, and stores it in a gameplay container within reach that has room for it.
- **Detached parts may fall loose.** When this is off, a detach is refused if no gameplay container in reach has room. When it is on, the part becomes a one-part vessel instead ([furniture.md](furniture.md#one-object-four-forms)), at its pose and with its structure's velocity.

Rules carried over from [furniture.md](furniture.md#storage):
- Dismantling a part that holds items is refused.
- Detaching keeps the part's contents.
- Removing a part is refused while it would cut the vessel in two ([Starting vessels and buildings](#starting-vessels-and-buildings)).

## Assembled parts

- **Any part can be stored** in a gameplay container big enough. Its stack names the part kind, and its volume and mass come from the part record.
- **Built: assembled parts as items.** Compiling game data appends an item to the item catalog for each part without parameters, under the part's own record ID: the part's name, the mass of its pieces, the volume of its bounding box, category general unless a `part_item` module names another (the basket is bulky), and the inventories of its gameplay container module, if it has one, which makes it a container item (stores it as a stack of one with its own ID, as a backpack is). The inventories must fit in that volume. Inventories, moves, saves and the wire treat it as any item; recipes output it, giving each container item a new ID, though no recipe takes a container item yet ([crafting.md](crafting.md)), and building places it ([Building from materials](#building-from-materials)). Dropped, it lies as the part, loose, holding what the item held, and picking up a loose part turns it back into its item with what the part holds ([inventory.md](inventory.md#loose-items)). Parametric parts are not items yet, since a stack would lose their parameters.
- **Folding is a property of the record**, not of furniture: a part or item record may have a folded form with a smaller volume. Today's container item rule stays: only an empty container folds.
- **Any part can be loose**, as a one-part vessel, not just furniture. Welding it merges its vessel into the structure ([furniture.md](furniture.md#one-object-four-forms)).

## Timing

Welding, building in place, dismantling and detaching are instant once their inputs and room are found. Construction time, half-built parts and characters doing the work come with the character action state machine and gameplay colony jobs (roadmap R13, [gameplay_colony_jobs.md](gameplay_colony_jobs.md)).

## Parametric parts

- **Native shape kinds (built).** A part record may name a shape kind built into the engine instead of writing out its pieces and mounts, and bound each of the kind's parameters with a minimum and a maximum. A part in a structure stores one float per parameter, finite, in range and never −0; a structure breaking this is invalid, on the wire and in saves. Records without a shape kind keep the pieces and mounts written in their data. The kinds are the straight, bent and hinged corridors, and a solid cube whose edge is its parameter (used by loose items, [inventory.md](inventory.md#loose-items)). Modders make new corridors in JSON from these kinds; a new kind of shape needs an engine update.
- **Geometry per part (built).** Everything that reads pieces or mounts (welding, picking, snapping, physics, mass and drawing) resolves them for the part, so a kind's parameters change all of these together.
- **Kinds.** Each takes its cross-section (width, height, wall thickness) from the record, with the floor and ceiling spanning the full width and hull-end mounts at both ends:
  - straight corridor (built): its length;
  - bent corridor (built): its angle about a bend radius from the record, as segments of at most 15°;
  - hinged corridor (built): two halves on a hinge, its angle between the record's limits ([Joints](#joints)).
  - Ports in corridor walls are planned.

  Kinds without a cross-section: the cube of loose items, its edge; and for felled trees ([natural_resources.md](natural_resources.md#felling-and-cutting-up)) a twelve-sided cylinder up from the part origin, its length and radius, and a tree crown of the record's canopy shape, cone or round, its height and radius (built).
- **Choosing parameters (built).** The Build window has a slider for each parameter of the selected part; the builder keeps the chosen values per part kind. A parameter is fixed once its part is welded.
- **Figures follow geometry:** mass is density times the shape's volume (built), and module figures such as a tank's capacity will come from the shape ([Building fairly](#building-fairly-plan)).
- **Fitting between two ends (built).** **G** on a free hull end chooses it; aiming at a second free hull end then poses a straight or bent corridor on the first and solves directly for the length or angle that makes it meet the second, clamped to the record's bounds. The preview is red when the corridor doesn't weld to the second end's part. Welding it is an ordinary weld command carrying the parameters: the authority records welds at both ends, closing a loop.
- **Not WebAssembly.** Shapes are data; scripts are for behaviour that data cannot express ([game_data.md](game_data.md#kinds-of-script)).

## Joints

- **One flat layout (built).** A vessel's `structure_layout` is one list of parts at their poses as built, with no groups. A weld records every pair of part segments that touch when a part is welded, so welds form a graph that may hold loops. A hinged part has two segments, its halves; every other part has one.
- **Bodies (built).** Bodies follow from the layout and are never stored: segments joined by welds move together, and so do a hinged part's two halves when it was built rigid. A hinged part not built rigid splits them. Body 0 is the heaviest ([Starting vessels and buildings](#starting-vessels-and-buildings)); the others follow in the order of their first segment. Each body has its own pose and velocities, on the wire and in saves.
- **Rigid or flexible (built).** A hinged corridor is chosen rigid or flexible in the Build window before welding. Its angle parameter is then fixed for a rigid one, and the starting angle and first target for a flexible one.
- **Hinges (built).** Each flexible hinged part becomes a Jolt hinge with limits from its record, and the two bodies it joins don't collide with each other.
- **Drive (built).** Until hydraulics exist, a hinge holds a target angle with a motor of limited torque from the record. A character on its Hinge lever turns the target with the seat's Turn axis (seat axis 1, A and D), at the rate its seat kind gives, 30° a second. Hydraulic cylinders replace the motor ([simulation.md](simulation.md#fluids-plan)).
- **Welding onto a turned body (built).** Picking, snapping and welding use the layout as it stands, with each hinge at its current angle. The authority stores the new part's pose as built. A part whose welds would touch several bodies is refused ("Straighten the hinge first") unless those bodies still sit as they were built relative to each other.
- **Removal (built)** is refused while it would cut the vessel in two, across welds and hinges alike.
- **Saves** keep each body's pose and velocities and each hinge's target, but not the constraint's accumulated impulses, so a reload starts each hinge from rest.
- **Connections** stay within one body for now; one that would cross a hinge is refused. Later they pass through the sockets of the hinged part, as through a pass-through.
- **Carriers (built).** A character or a loose part such as a crate is carried by the compartment it is in, and so by that compartment's body, with the compartment's floor as down ([simulation.md](simulation.md#carry)). Each half of a hinged corridor is its own compartment.

## Starting vessels and buildings

- **Any first part (built).** **Build new vessel or building** enters build mode without a vessel, flying the camera as a free spectator. The part chosen in the Build window follows the pointer, standing on local gravity, facing away from the camera and turned by the build rotation: on terrain the pointer aims at within 60 m, it rests on it, and otherwise it floats 12 m ahead. Clicking starts a vessel from it with its chosen parameters, and build mode carries on with that vessel. The frame is an ordinary part that nothing requires.
- **Origin at the heaviest body (built).** A vessel's origin is the centre of mass of its heaviest body by its parts' mass, with ties going to the body holding the lowest part id. It is recomputed on every layout change and only translates: every part's stored pose moves by the same offset, the vessel keeps its orientation and every body keeps its place in the world. That body is body 0, and the vessel's radius, and with it its simulation group's bounds, stays tight.
- **Removing the last part (built)** deletes the vessel.
- **No splitting by removal.** Removing, dismantling or detaching a part is refused while it would cut the vessel in two, across welds and hinges alike. Only damage splits vessels (roadmap R6).
- **Foundations (built).** A part record with a `foundation` module is a foundation; vanilla's is a 3 × 3 m concrete slab 0.6 m thick. A body holding a foundation is static and never moves; a vessel with one is a building. Bodies of a building beyond a flexible hinge swing on it unless they hold a foundation too. A hinged part can't be a foundation, as both its halves would be held still.
- **Foundations touch terrain when placed or welded (built)**, within 0.1 m at a vertex or face centre, as a first part or onto anything, so a landed ship can become a base but a flying one can't anchor. Afterwards a foundation stays where it is whatever happens to the terrain: dug away, it floats in place.
- **Removing a foundation (built)** frees its body. A building left without one becomes a free vessel and falls as any vessel does.
- **Simulation (built).** A building is a vessel at rest: it joins simulation groups as a landed vessel does and, unattended, holds its pose as landed vessels do ([simulation.md](simulation.md#gravity)). A group holding a building keeps its origin at rest, as for terrain colliders.

## Order of work for structures

1. **Parameters and corridors (built).** Parameters on parts, shapes per part instead of per kind, the straight and bent corridors.
2. **Bodies and joints (built).** Vessels of several bodies, carriers by compartment and body, the hinged corridor with its motor and seat.
3. **Fitting (built)** between two ends.
4. **Any first part (built)**, the origin at the heaviest body and removing the last part.
5. **Foundations (built).**

## Building fairly (plan)

A player who builds as an engineer would must never lose to one who exploits the rules; rewarding what breaks immersion punishes seeking it.

- **Figures follow geometry.** A part's mass, capacity and every other gameplay figure follow from its shape. None can be set apart from it, so stretching a tank stretches its capacity and its mass together.
- **Bounded parameters.** A part record whose shape has parameters bounds each of them, so no part is vanishingly small or absurdly large.
- **No overlap.** Parts and connections can't overlap, as today.
- **Keep-clear volumes.** A part record may declare space that other parts must leave empty, checked at welding like overlap:
  - a seat's operator space, larger than its collider;
  - a door's swing;
  - an engine's exhaust, which must clear its own vessel, even when aimed at a door wide enough. Later, engines also cast their exhaust each tick and push what it hits, which covers parts that move into it.
- **Simulation before rules.** Where the simulation decides an outcome, no building rule is added. An intake inside a compartment draws the compartment's air once compartments have air, for better or worse.

## Order of work

These steps are not on the [roadmap](roadmap.md) yet.

1. **Recipes and crafting environments** ([crafting.md](crafting.md)).
2. **Building in place** from the material sources (built, without the crafting environment), then **dismantling**.
3. **Assembled parts in storage**: the part stack, folded part forms, welding from storage, and detaching into storage. This needs part storage (R5).
4. **Loose parts (built)**: detaching into the world as a one-part vessel, and attaching a loose part by merging its vessel, with B in build mode ([furniture.md](furniture.md)). Detaching a part that would cut its vessel in two is refused.

## Open questions

- **What dismantling yields when a part has several recipes.** One option is that a part remembers the recipe that built it and dismantling returns that recipe's inputs. Another is that each part record names a dismantling recipe.
- **Who may dismantle or detach** parts of someone else's vessel or building ([roadmap.md](roadmap.md#factions)).
