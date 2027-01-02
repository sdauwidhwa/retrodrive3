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

The first resources are **coal** and **white metal ore**, with **loose stones** picked up and **wood sticks** and **plant fiber** snapped off trees by hand for the first tools ([crafting.md](crafting.md#first-material-chain)). The full gameplay design is still to be written.

## Deposits

`gameplay/deposit.hpp` places deposits from the world seed and the generated (unedited) terrain field alone. A deposit therefore never moves, and only how much was taken from it is state. A deposit's content is an item stack: the item its resource names and a count. Extraction moves units of that item out.

Which resource a deposit holds comes from the [biome](#biomes) at its centre: the biome's `deposits` list, by weight. A biome with an empty list has no deposits. Each deposit also has a purity and an ease of extraction ([mixtures.md](mixtures.md#deposit-grades)); the paces below are for an ease of 1 and a neutral tool.

- **Finite deposits** sit half buried at the surface: one cell in 40 m holds at most one, and about four cells in five do where the ground allows. The body's centre is 0.3 radii below the surface. Placement is refused unless a ring of points under its base is all rock, so deposits never float in the air. Its count is drawn from the resource's `finite_count_minimum` and `finite_count_span`, growing with the deposit's size: 3000 to 9000 coal, 2000 to 6000 white metal ore or 800 to 2400 stones, so one deposit lasts a long while.
- **Cores** are large bodies, 25 to 45 m in radius, buried 15 to 40 m under the surface: one cell in 1.5 km holds at most one. Placement is refused unless rock surrounds the whole body. A core never runs out; its count is zero.

A deposit's ID is its class and grid cell. The client finds deposits near the camera a few cells per frame; the debug overlay (F3) lists the nearest ones. Holding a shovel, pickaxe or other tool [marks](main.md#markers) the finite deposits it works on.

## Extraction

- **By hand.** A character within reach of a finite deposit's surface gathers from it (`gather_command`, Gather on the [interaction panel](key_bindings.md#interaction-panel)) until stopped or until nothing more comes of it: the deposit is empty or out of reach, the hand no longer works on it, or there is no room for the next unit. The target is saved with the character and sent in snapshots. What it works with is the item in its main hand ([inventory.md](inventory.md#holding)) if that has a `hand_extractor` module for the deposit's resource, or its bare hands (`bare_hands` on the character record) when the main hand is empty; nothing while it carries something bulky. Each extractor lists the deposit resources it works on, with its reach and pace. Vanilla:
  - bare hands: loose stones, 2 m reach, 0.6 s a unit;
  - stone shovel: white metal gravel, 0.6 s; crude white metal shovel 0.3 s;
  - stone pickaxe: coal, 1 s; crude white metal pickaxe 0.5 s;
  - the hand extractor, which is spawned only: coal and white metal gravel, 0.3 s.

  The panel names the tools a deposit needs when none is in hand. One unit goes into the character's inventories each time its pace elapses: its own inventories first, then container items inside them, depth first; then storage within its inventory reach, such as a basket set down beside the character; loose items take it only into the container items lying among them. Nowhere to put it wastes the unit's work, takes nothing from the deposit and stops the gathering. An emptied deposit disappears. A deposit shrinks as it empties.
- **Snapping off trees.** Gathering from a tree trunk within bare hands' reach of its surface snaps it off with bare hands, at their pace; nothing while the main hand holds something other than an axe, which [fells](#felling-and-cutting-up) the tree instead, or the character carries something bulky. A tree gives its species' `snap_items` in turn, `snap_per_metre` units per metre of its height. One goes where an extracted unit goes, and a full inventory wastes the work, snaps nothing off and stops the gathering. A stripped tree still stands and looks the same. The panel names the species and what is left.
- **Core drill.** A vessel part with a `core_drill` module, fitted in a hull port. Its module sets the rest speed, reach and pace; the core drill's are 1 m/s, 60 m and one unit a second. While the vessel moves slower than its rest speed and the drill is within its reach of a core's surface, it puts a unit into the first part with storage whose centre is within the drill's storage reach (3 m), in the same simulation group, loose or fixed, by vessel and then part ID. Without one, the unit is lost.
- **Excavator.** A part with an `excavator` module digs the nearest finite deposit whose surface is within its `reach` (4 m), without an operator, while its light shaft turns. Like a [crafting machine](crafting.md#powered-machines) it holds the shaft back by its `load` times the shaft's speed, and each `work_per_unit` (150 J) that takes digs one unit into its own Output (450 L). It stops when that is full or the deposit is empty. Characters empty it: nothing else takes from it or puts anything in. The work done toward the next unit is saved.

All of these, and axe strokes, run in the authority's tick, between commands and physics, in group and ID order.

## Felling and cutting up

- **Felling.** Gathering from a standing tree within an axe's reach of its trunk, with the axe in the main hand, fells it. The first stroke records the tree felled and puts a structure in its place, three parametric parts welded in a line ([construction.md](construction.md#parametric-parts)), named by the species (`root_part`, `trunk_part`, `crown_part`):
  - the root, a cylinder with a foundation, from the trunk's sunk base up to the ground, found in 5 cm steps up to 3 m;
  - the trunk, a cylinder from there to where the crown starts;
  - the crown, a cone or a round body like the drawn crown, to the top.

  Parts welded in one body must not overlap, so the trunk is a straight cylinder ending at the crown, where the drawn trunk tapers into it; that and twelve-sided rings in place of six are the visible change. The generated tree is no longer drawn and loses its collider at once. The structure belongs to no faction, so anyone can cut it up and nobody can build on it or remove its parts in build mode. At the vessel limit nothing is felled and the gathering stops.
- **Strokes.** An item with a `chopping` module is an axe, with a reach, seconds per stroke and work per stroke. Gathering from a part (`chopped_part`: vessel and part) strikes it once per stroke; the stroke that fells a tree lands on its root, and the gathering goes on there. A part with a `choppable` module is destroyed after `work_per_cubic_metre` times its volume in work; the work done is the part's `damage`, from 0 below 1, kept in the layout, so it is saved and sent with it. A part can be cut only when removing it leaves the rest whole, so a standing tree's trunk waits for its root. The gathering stops once the part is destroyed or out of reach, measured from the character to the part's bounds, or the axe leaves the main hand.
- **Destroyed parts.** A destroyed part leaves its structure, and each of its `yields` gives `per_cubic_metre` times its volume, rounded down. Each unit goes where an extracted unit goes; what has no room lies at the part's centre in loose items piles of up to 1 m³, stacked upward clear of what lies there, whatever the Dropped items rule ([inventory.md](inventory.md#loose-items)); past the vessel limit the rest is lost. Cutting through the root frees the rest, which starts toppling away from the character.
- **Vanilla.** The stone axe has 2 m reach, a stroke a second and 1 work a stroke; the crude white metal axe 2. One tree root part for all species takes 120 work per m³ and gives 60 wood chunks (5 L, 3 kg) per m³. Each species has its trunk and crown parts in its colours: trunks of 600 kg/m³, 15 work and 60 wood chunks per m³; crowns of 8 kg/m³, 0.1 work and per m³ 0.6 sticks, 0.4 fiber and 0.2 wood chunks. A stone axe fells the headless check's 17 m slate fir in 14 s, cuts up its crown of about 148 m³ in 15 s into 88 sticks, 59 fiber and 29 wood chunks, and its trunk in 9 s into 32 wood chunks.

## Sources of the first chain

These feed the first material chain in [crafting.md](crafting.md#first-material-chain).

- **Ground pickups (built).** Loose stones are finite deposits taken with bare hands, in every surface biome.
- **Snapping off trees (built).** Bare hands snap wood sticks and plant fiber off standing trees in turn; see [Extraction](#extraction). In vanilla every species gives sticks then fiber, 3 to 5 units per metre: about 50 off a 17 m slate fir. Biomes without trees have neither.
- **Ores as gravel (built).** White metal ore lies as gravel, dug with a shovel, not as hard chunks: a stone pickaxe that could break stone would make no sense. Pickaxes take coal only, for now. Cores give the same ore to core drills.
- **Tools match deposits (built).** See [Extraction](#extraction).
- **Felling trees (built).** An axe in the main hand fells a tree and cuts it up into wood chunks, sticks and fiber; see [Felling and cutting up](#felling-and-cutting-up).

## Biomes

A biome is a game data record (`biomes.json`, `gameplay/biome.hpp`): a name, a layer, a weight, temperature and humidity ranges, a rock colour palette, the deposit resources found in it, by weight, and the [trees](#trees) growing in it. Which biome holds a point follows from the seed, the unedited terrain and the records alone, so it is never stored, and digging never changes it.

### Biome climate

The biome climate of a point (`biome_climate`, `biome_climate_at` in `gameplay/biome.hpp`) is a smooth field of the point and the air's climate. The biome pick tests records against the climate of zoomed cells around the point instead ([Pick](#regions-pick-and-colour)), so near a border the biome and the air can disagree by a few kelvin. It has three measures:

- **Humidity**, 0 to 1, comes from smooth noise at the point with a wavelength of 16 km. Values near 0.5 are commoner than the extremes; a range of 0 to 0.25 covers about a quarter of the world.
- **Temperature** is in kelvin. It starts from smooth noise like humidity, spread from 253.15 K (-20 °C) to 323.15 K (50 °C) and called the datum climate, then falls about 11.7 K for every km of the point's height (`k_biome_lapse_rate`), clamped between 200 K and 323.15 K. Height is the ground's elevation plus the point's height above the generated surface; underground points take the ground's elevation alone. Elevation (`biome_elevation`) is how far the two broadest noise bands (32 km and 4 km) raise the ground above the bare web, the generated surface before noise: it measures mountains and basins, not height above the ground, and is the same function at every LOD. Across link surfaces it runs from about -3 km to +3 km (5th to 95th percentile). So warm places get snow on their peaks, cold places are snowy except in deep valleys, and hot places stay bare. A biome's `temperature` and `humidity` ranges must hold the values of the cell its depth decides in.
- **Depth** is the point's distance below the generated surface, negative above it. It picks one of four layers, and a biome's `layer` must match: sky from 60 m above the surface, surface down to 40 m below, underground to 200 m, deep underground below that. Terrain piled above the generated surface stays in the surface layer up to 60 m. Meshes coarser than LOD3 (beyond about 128 m) show the surface layer everywhere: their vertices lie off the full-detail surface by up to a cell, and their fields leave out finer noise (about 10 m off at LOD9, 100 m at LOD12), so measured depth there would be noise. Dug pits and tunnels therefore show their layers only up close.

Compiling the game data refuses biomes that leave a biome climate without a biome, naming the layer, temperature and humidity.

The air temperature ([main.md](main.md#environment)) is this temperature; there is no other. Because height counts altitude above the ground, flying 3 km above a valley floor is as cold as standing on a 3 km peak, about 35 K colder than the datum. Caves have the climate of the ground above them. Across link surfaces the ground air runs from about -34 °C to 50 °C (5th to 95th percentile).

### Biome tree

A biome may name a `parent`, a biome it subdivides, as Red dunes and Rust crags subdivide Rust barrens. Biomes without a parent are top-level. The child names the parent, so a data patch adds children under another patch's biome without editing it. A child must have its parent's layer, and the tree is at most four levels deep (`k_biome_tree_depth`); compiling the game data refuses anything else, as well as parents that loop.

The pick descends the tree: first among the top-level biomes, then among the children of the winner, and so on. Siblings compete only by weight, unless a child narrows the temperature or humidity ranges; then it competes only in cells whose climate fits it. A biome whose children all fail to fit, or that has none, is the result. Each depth picks in cells of its own zoom level: top-level biomes in whole regions, their children in 1024 m cells, then 256 m and 64 m (`k_biome_zoom_levels_per_depth`). The cells nest, so a child's patches always lie inside its parent. Coverage is checked for top-level biomes only.

Since every biome on the way down is a full record, a parent needs its own palette: distant terrain shows the parent where its children's patches are finer than the mesh can show (see Colour), so its palette should sit between its children's. Children carry their own deposits.

### Regions, pick and colour

- **Regions.** The world is split into cubes of 4096 m. Six zoom steps down to 64 m cells roughen their edges: at each step a cell takes the region of the neighbouring parent on its side instead of its own with a chance of 0.2. A point's region is found by walking up from its 64 m cell, one hash per step, with no neighbours to evaluate. The random picks of the three axes drift apart between neighbouring cells, so region borders are ragged and speckled rather than smooth. Every depth of the biome tree decides in the point's zoomed cells (below), so borders between climates are ragged the same way.
- **Pick.** Every depth of the [biome tree](#biome-tree) follows one rule. It decides in the point's zoomed cell of its own level (the region, then 1024, 256 and 64 m), among the candidates whose ranges fit the climate at that cell's centre and whose layer fits the point's depth; finer zoom steps copy the decision, and nothing is checked at the point. The two coarsest depths read the climate of the zoomed 1024 m cell instead of their own, so snow caps survive at mountain scale (`k_climate_level`). Each candidate draws a number from the cell and its own record ID and scores it raised to one over its weight; the highest wins. Biomes that fit the same climate therefore take whole cells each instead of mixing, and a biome a data patch adds takes only the cells it wins. Climate borders become staircases of 1024 m cells roughened by four zoom steps, and a biome occasionally spills a cell or two into a climate it does not fit.
- **Colour.** `terrain_color` blends the palettes of the biomes picked in the regions of the eight 64 m cells around a vertex, so region borders fade over a cell. A distant mesh stops the zoom steps at cells of at least two vertex spacings, so its borders are the smoother outline of the near ones instead of aliased speckle, and the pick stops at the depth whose cells it still reaches: meshes stop showing 64 m patches beyond about 2 km, 256 m patches beyond about 8 km and 1024 m patches beyond about 32 km, where only top-level biomes remain. Within a biome, noise at 1500 and 600 m moves along its palette; finer shading is the same for every biome.
- **Vanilla.** Snow takes the coldest surface temperatures, up to 263.65 K (-9.5 °C); four surface biomes split the rest at 288.15 K (15 °C) and humidity 0.5; Rust barrens splits into Red dunes and Rust crags as an example of the tree; one biome fills each other layer. Their colours are far apart so that biomes are easy to tell apart while tuning. On 980 sampled link surface points Snow covers 20 %, the other top-level biomes 14 to 26 % each, and Red dunes and Rust crags 14 % and 11 %. By datum temperature: hot places (35 °C and up) have 1 % snow, spilled across borders; warm ones 11 %, more than half of the ground above 2 km and none below -1 km; cold ones (under 5 °C) 42 %, but only 2 % below -1 km. Along a line a biome runs about 1.5 km on average. Finite deposits lie in the surface layer and cores, 40 to 85 m deep, underground.

| Biome | Layer | Temperature | Humidity | Colour |
|---|---|---|---|---|
| Rust barrens | surface | 288.15 K and up | 0 to 0.5 | red-orange |
| └ Red dunes | surface | any | any | light orange |
| └ Rust crags | surface | any | any | dark red-brown |
| Olive moor | surface | 288.15 K and up | 0.5 to 1 | green |
| Slate fields | surface | 263.65 to 288.15 K | 0.5 to 1 | blue |
| Mauve wastes | surface | 263.65 to 288.15 K | 0 to 0.5 | purple |
| Snow | surface | up to 263.65 K | any | white |
| Open sky | sky | any | any | cyan |
| Bedrock strata | underground | any | any | yellow |
| Deep crust | deep underground | any | any | near black |

## Trees

A tree species is a game data record (`tree_species.json`, `gameplay/tree.hpp`): a name, a cone or round crown, ranges of height and trunk radius, the crown's radius and base as fractions of the height, trunk and crown colours, what bare hands [snap off](#extraction) it, and the parts it is [felled](#felling-and-cutting-up) as. A biome lists the species growing in it by weight (`trees`) and a `tree_density` in trees per hectare.

- **Placement.** `trees_in_cell` places the trees of a 32 m tree cell from the seed, the biome and the unedited surface, so digging never moves a tree; only what was snapped off and whether it was felled is state. The cell's biome is the one where its centre meets the surface, and gravity at its centre gives up; a cell in gravity under 2 m/s² grows none. Each of 48 candidates draws its random numbers first, so refusing one never moves another. A candidate is kept with the density over 468 per hectare (what 48 candidates give on flat ground), projected onto the surface, and refused outside the cell, on slopes steeper than 40°, within 1.5 m of another trunk, or where the ground half-way up or at the top of the tree is rock, so caves and overhangs stay bare. Trunks stand along gravity's up, sunk so that slopes never show under them. A tree's ID is its cell and candidate index.
- **Cost.** Placing a cell takes about 0.1 ms, at most about 1 ms, once the 32 km environment chunk around it exists; the first reading in an environment chunk takes about 70 ms, and an actor in it has already paid that.
- **Simulation.** Trees wake under hard interest ([main.md](main.md#gameplay-world-and-terrain)), from the same reach as terrain colliders. Each standing tree whose trunk comes within an actor's reach gets its own static cylinder, of the trunk's radius and the tree's full height, installed and removed in tree ID order and kept a second after it was last needed. A trunk rises at most 60 m along gravity's up, so the cells searched run that far down from each actor. A cell not yet placed is placed within the tick; the game state keeps placed cells (`game_state::trees_in_cell`).
- **Drawing.** Clients place and mesh blocks of 4×4×4 tree cells (128 m) in runtime jobs, nearest first, within 512 m by cubic distance, one merged mesh per block: trunks and crowns of six-sided rings with smooth normals, in the species' colours. Terrain meshes of LOD5 and coarser (beyond 256 m) blend each biome's mean crown colour over the rock by the share of flat ground its crowns would cover if scattered at random, 1 − e^(−density × mean crown area). Drawn trees and tinted ground overlap from 256 to 512 m, so no gap shows. The tint ignores slopes, so distant cliffs in forested biomes look green. Felled trees are left out; a block with a newly felled tree is built again and keeps its old mesh until the new one is uploaded. The debug overlay lists the nearest trees.
- **Vanilla.** Measured on 984 cells at link surface points, spacing and slopes leave about three quarters of the density in the forests.

| Species | Crown | Height | Grows in, trees per hectare (measured) |
|---|---|---|---|
| Moor broadleaf | round | 9 to 17 m | Olive moor, 80 % of 220 (156) |
| Slate fir | cone | 10 to 24 m | Olive moor, 20 % of 220; Slate fields 120 (89); Snow 30 (23) |
| Mauve spire | round, high | 6 to 14 m | Mauve wastes 60 (46) |
| Rust thorn | round | 3 to 6 m | Rust crags 20 (18) |

Rust barrens and Red dunes are bare.

### Planned

- **Sawmill.** A sawmill turns a felled trunk into planks and long sticks; crowns could also give leaves.
- **Blasts.** A blast records every tree in its sphere felled, so a barrage stays a few records. The 20 farthest from its centre become loose trees; the rest are obliterated. An edit that leaves tree bases in open space treats those trees the same way.
- **Loose trees** are structures, saved like vessels, so a save and load continue a fall. They hold no interest of their own: once no hard interest covers one, its group pauses where it is until interest returns ([simulation.md](simulation.md#pausing-plan)). Loose trees and debris kept outside hard interest share one world limit; past it, the oldest are removed. Only leaving interest removes them: saving and loading never does.
- **Projectiles.** A shell is saved and, like an actor, is a hard interest: the chunks along the segment it covers each tick are built within the tick, so it keeps them loaded and its flight never depends on runtime job timing. Each projectile kind has a maximum flight time, in vacuum too; past it, the shell is removed. It tests the segment it covers each tick against the terrain and tree cylinders it crosses, woken like colliders in the same tick. Only trunks stop shells; canopies do not. Firing queues the cells along the predicted path under soft interest, which can only make them ready sooner. Chunks far from the surface are classified as empty from one sample, so a shell in the open costs little.
- **Drawing layers.** Per viewer, by distance:
  - Very far: no trees; the terrain takes the trees' colour (built).
  - Far: a blanket, a canopy shell with thickness over forested ground, built with the terrain mesh.
  - Mid: individual trees, without collision (built, as the drawn trees).
  - Near: the trees the simulation has awake. Today they are drawn like mid trees.

  Mid and near hide felled trees (built). Very far and far ignore felling.

## State, saves and the wire

The authority keeps the taken count of each finite deposit something was taken from, and the snapped count and felled flag of each tree something was snapped off or that was felled, each with a revision; a felled tree never stands again. Saves store both lists in the simulation checkpoint. A server sends changed records as `deposit_states` and `tree_states` before each vessel snapshot, in revision order. The state hash includes them, a character's target and its progress, and the damage of parts.

## Models

`assets/deposits/{coal,white_metal}_{deposit,core}.gltf`, and `loose_stone_deposit.gltf` are written by `scripts/generate_deposit_assets.py`: flat-shaded repetitions of icosahedra, octahedra and hexagonal crystals, the ores on a rock or gravel base, within a unit radius with +Y along the surface normal. The game scales them to each deposit's radius. Run the script again after changing it; the output only changes when the script does.
