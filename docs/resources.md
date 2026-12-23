# Resources

How raw materials sit in the world and how they are taken. Terrain has only a colour; resources are separate objects. Digging never changes a deposit, and extracting never changes the terrain.

## Material classes

To avoid clashing with real-world chemistry, the game names its basic resources by class. A material is a descriptive word plus one of these:

| Class | Property | Role |
|---|---|---|
| metal | Mechanical | Structure, tools, machines |
| silver | Energy | Consumed and converted; real alkaline metals fold into this class. A catalyst. |
| gold | Stable, soul | A catalyst |

Burning is named by role the same way. The **acid agent** is what burns other substances, in the narrative and in code alike; air carries some. The **combustible** is what it burns: fuels such as coal. Neither word claims a real chemical model.

The first resources are **coal** and **white metal**. The full gameplay design is still to be written.

## Deposits

`gameplay/deposit.hpp` places deposits from the world seed and the generated (unedited) terrain field alone. A deposit therefore never moves, and only how much was taken from it is state. A deposit's content is an item stack: the item its resource names and a count. Extraction moves units of that item out.

- **Finite deposits** sit half buried at the surface: one cell in 40 m holds at most one, and about one cell in five does. The body's centre is 0.3 radii below the surface. Placement is refused unless a ring of points under its base is all rock, so deposits never float in the air. Its count is drawn from the resource's `finite_count_minimum` and `finite_count_span`, growing with the deposit's size: 30 to 90 coal or 20 to 60 white metal.
- **Cores** are large bodies, 25 to 45 m in radius, buried 15 to 40 m under the surface: one cell in 3 km holds at most one. Placement is refused unless rock surrounds the whole body. A core never runs out; its count is zero.

A deposit's ID is its class and grid cell. The client finds deposits near the camera a few cells per frame; the debug overlay (F3) lists the nearest ones.

## Extraction

- **By hand.** A character holding an item with a `hand_extractor` module anywhere in its inventories (the hand extractor: 2.5 m reach, 30 ticks a unit), within its reach of a finite deposit's surface, holds `walker.extract` (H) while aiming at it. One unit goes into the character's inventories each time its pace elapses: its own inventories first, then container items inside them, depth first. A full inventory wastes the unit's work but takes nothing from the deposit. An emptied deposit disappears. A deposit shrinks as it empties.
- **Core drill.** A vessel part with a `core_drill` module, fitted in a hull port. Its module sets the rest speed, reach and pace; the core drill's are 1 m/s, 60 m and one unit a second. While the vessel moves slower than its rest speed and the drill is within its reach of a core's surface, it puts a unit into a cargo crate within 3 m of the drill, in the same simulation group. Without such a crate, the unit is lost.

Both run in the authority's tick, between commands and physics, in group and ID order.

## Planned sources

Design only. These feed the first material chains in [crafting.md](crafting.md#first-material-chains-planned).

- **Loose stone.** A finite deposit resource that a character takes by hand, with no tool. It gives the first stone, for stone tools.
- **Gravel ores.** Coal and white metal also come as gravel deposits. Gravel is dug with a shovel, and white metal gravel is smelted into white metal.
- **Tools match deposits.** The `hand_extractor` module will say which deposit resources it works on, so a shovel digs gravel and not crystal bodies. Today any hand extractor works on any finite deposit.
- **Trees.** Placed like finite deposits, from the seed and the unedited terrain, so only how much was chopped is state. An axe chops a tree into logs; a chopped tree disappears.
- **Biomes.** Which trees grow and which deposits occur where. There is no biome system: terrain has only a colour, from `terrain_color`. A biome would be a deterministic function of the seed and position, like that colour, and could tint it too. Biomes need their own design before trees.

## State, saves and the wire

The authority keeps the taken count of each finite deposit something was taken from, with a revision. Saves store that list in the simulation checkpoint. A server sends changed counts as `deposit_states` before each vessel snapshot, in revision order. The state hash includes the counts and extraction progress.

## Models

`assets/deposits/{coal,white_metal}_{deposit,core}.gltf` are written by `scripts/generate_deposit_assets.py`: flat-shaded repetitions of icosahedra, octahedra and hexagonal crystals on a rock base, within a unit radius with +Y along the surface normal. The game scales them to each deposit's radius. Run the script again after changing it; the output only changes when the script does.
