# Resources

How raw materials sit in the world and how they are taken. Biomes decide the colour of the rock and which deposits occur where; resources are separate objects. Digging never changes a deposit or a biome, and extracting never changes the terrain.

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

Which resource a deposit holds comes from the [biome](#biomes) at its centre: the biome's `deposits` list, by weight. A biome with an empty list has no deposits.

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
- **Trees in biomes.** Biome records get a field for the trees that grow in them.

## Biomes

A biome is a game data record (`biomes.json`, `gameplay/biome.hpp`): a name, a layer, a weight, temperature and humidity ranges, a rock colour palette and the deposit resources found in it, by weight. Which biome holds a point follows from the seed, the unedited terrain and the records alone, so it is never stored, and digging never changes it.

### Biome climate

The biome climate of a point (`biome_climate`, `biome_climate_at` in `gameplay/biome.hpp`) is what the biome records are tested against. It has three measures:

- **Temperature** and **humidity**, each 0 to 1, belong to the point's region (below). They come from smooth noise at the region's centre with a wavelength of four regions, so neighbouring regions have similar climates. Values near 0.5 are commoner than the extremes; a range of 0 to 0.25 covers about a quarter of the world. A biome's `temperature` and `humidity` ranges must hold them.
- **Depth** is the point's distance below the generated surface, negative above it. It picks one of four layers, and a biome's `layer` must match: sky from 60 m above the surface, surface down to 40 m below, underground to 200 m, deep underground below that. Terrain piled above the generated surface stays in the surface layer up to 60 m. Meshes coarser than LOD3 (beyond about 128 m) show the surface layer everywhere: their vertices lie off the full-detail surface by up to a cell, and their fields leave out finer noise (about 10 m off at LOD9, 100 m at LOD12), so measured depth there would be noise. Dug pits and tunnels therefore show their layers only up close.

Compiling the game data refuses biomes that leave a biome climate without a biome, naming the layer, temperature and humidity.

### Regions, pick and colour

- **Regions.** The world is split into cubes of 4096 m. Six zoom steps down to 64 m cells roughen their edges: at each step a cell takes the region of the neighbouring parent on its side instead of its own with a chance of 0.2. A point's region is found by walking up from its 64 m cell, one hash per step, with no neighbours to evaluate. The random picks of the three axes drift apart between neighbouring cells, so borders are ragged and speckled rather than smooth: on a link surface a biome runs about 1 km on average. Smooth noise bending the region grid would give coherent winding borders instead, should the speckle look wrong.
- **Pick.** Among the biomes that fit the biome climate, each draws a number from the region and its own record ID and scores it raised to one over its weight; the highest wins. The whole region at one layer takes the same biome, so biomes that fit the same climate take whole regions each instead of mixing, and a biome a data patch adds takes only the regions it wins.
- **Colour.** `terrain_color` blends the palettes of the biomes at the eight 64 m cells around a vertex, so borders fade over a cell. A distant mesh stops the zoom steps at cells of at least two vertex spacings, so its borders are the smoother outline of the near ones instead of aliased speckle. Within a biome, noise at 1500 and 600 m moves along its palette; finer shading is the same for every biome.
- **Vanilla.** Four surface biomes split temperature and humidity at 0.5, plus one biome in each other layer. Their colours are far apart so that biomes are easy to tell apart while tuning; Open sky is white. Finite deposits lie in the surface layer and cores, 40 to 85 m deep, underground.

| Biome | Layer | Temperature | Humidity | Colour |
|---|---|---|---|---|
| Rust barrens | surface | 0.5 to 1 | 0 to 0.5 | red-orange |
| Olive moor | surface | 0.5 to 1 | 0.5 to 1 | green |
| Slate fields | surface | 0 to 0.5 | 0.5 to 1 | blue |
| Mauve wastes | surface | 0 to 0.5 | 0 to 0.5 | purple |
| Open sky | sky | any | any | white |
| Bedrock strata | underground | any | any | yellow |
| Deep crust | deep underground | any | any | near black |

## State, saves and the wire

The authority keeps the taken count of each finite deposit something was taken from, with a revision. Saves store that list in the simulation checkpoint. A server sends changed counts as `deposit_states` before each vessel snapshot, in revision order. The state hash includes the counts and extraction progress.

## Models

`assets/deposits/{coal,white_metal}_{deposit,core}.gltf` are written by `scripts/generate_deposit_assets.py`: flat-shaded repetitions of icosahedra, octahedra and hexagonal crystals on a rock base, within a unit radius with +Y along the surface normal. The game scales them to each deposit's radius. Run the script again after changing it; the output only changes when the script does.
