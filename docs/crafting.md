# Crafting

Status: recipes, crafting environments, the craft command, the recipe list in the inventory window and the first material chain with the furnace are built ([Order of work](#order-of-work), steps 1 to 3).

Crafting turns items into other items and parts. Construction uses the same recipes to build parts in place ([construction.md](construction.md)).

## Recipes

A recipe is a record in a recipe catalog of the data patches ([game_data.md](game_data.md)).

- **Inputs and outputs** are lists of item stacks or part kinds. A recipe can have several outputs, such as an ingot and slag.
- **One item can have several recipes,** such as planks sawn by hand or at a sawbench.
- **A primary output.** Building in place runs only recipes that have exactly one primary output, the part being built; other outputs go to the material sources.
- **An environment** says where the recipe can run (see below).
- **Inputs come from the material sources:** the acting character's inventories and gameplay containers within its reach. Outputs go to the same places.
- **Instant for now.** Crafting time comes with the character action state machine (roadmap R13), as for construction ([construction.md](construction.md#timing)).

## Built

- **Catalogs.** `recipes.json` and `crafting_environments.json` in each data patch, edited in the Game Data Editor like the others.
- **A crafting environment** is a record with a name and `wz_always_available`. By hand has it set; others come from a `crafting_environment` module naming the record, on an item the character holds anywhere in its inventories (the tool kit gives Building tools) or on a part within the character's inventory reach. A data patch adds a station with data alone.
- **A recipe** names one environment, its inputs and its outputs. Each stack names exactly one of an item or a part, with a count; a part is the fully assembled part, held as an item ([construction.md](construction.md#assembled-parts)). Container items cannot be inputs or outputs yet; a parametric part can only be a single output, built in place ([construction.md](construction.md#building-from-materials)).
- **Building in place** runs recipes that make the part being placed ([construction.md](construction.md#building-from-materials)).
- **`craft_recipe_command`** runs a recipe once for a character of the player; a recipe making a parametric part is refused (`built_in_place_only`). The authority checks the environment, takes the inputs from the character's inventories (depth first, into container items) and then from parts with storage within reach, by vessel and part, and puts each output in the first of those places that admits it, a container item, such as a small crate, one at a time with a new ID. Container items cannot be inputs yet. All or nothing: `no_crafting_environment`, `missing_materials` or `container_full` change nothing.
- **In the inventory window**, the Crafting row below the containers lists every recipe in two lines. The first is its name, with what it makes when that is something else or more than one, and its environment unless every character has it. The second lists its materials with how many the character's inventories and storage within reach hold against how many it takes (Stone 2/3 · Fiber 1/1), and the environment it lacks (needs Furnace); the line is orange while anything is lacking. Craft is enabled when nothing is; room for the outputs is left to the authority, whose refusal shows under the footer.
- **Vanilla:** By hand, Building tools and Furnace; the [first material chain](#first-material-chain); a tool kit from 8 white metal shards by hand, and a small crate (a 0.32 m part with a 25 L hold, which fits in a backpack) from 6 shards with building tools.

## Crafting environments

| Environment | Provided by |
|---|---|
| By hand | Always available to a character |
| By hand with building tools | A tool item in the character's inventories, found by its module |
| Crafting table | A part with a crafting table module within reach |
| Furnace (built) | The furnace part within reach; its recipes list a combustible, such as coal, among their inputs |
| Press machine | A part with a press module within reach; later powered by the machine stratum |
| 3D printer | A part with a 3D printer module whose printing arms point at the site; works in build mode for building in place |

Environments are modules, so a data patch adds one by adding a module to a record. A recipe names the environment it needs.

## Powered machines

Decided and first built 2027-01-01: timed recipes, and a press and a lathe driven by shafts.

- **Timed recipes.** A recipe's `work`, in joules, is what a machine's shaft must do for one run. It is positive exactly for recipes whose crafting environment a machine provides, which characters cannot craft themselves.
- **Load.** While it works, a machine holds its shaft back by its `load` times the shaft's speed, and the power that takes, load × speed², goes into the recipe. So more power finishes it sooner, and a gearbox matches a fast or slow drive to it. Idle, only its small `drag` is left.
- **One drive for all.** Every machine has a light shaft socket. The press and the lathe also have a crank of their own, so that one character can run them: at its 100 W or so, 3 kJ take about 30 s.
- **Manned.** A machine works only while a character is on its seat; with an outside drive it need not crank.
- **Choosing.** The inventory window lists a machine's recipes under its inventories, with what it waits for. It repeats the chosen one while its staging inventory holds a run's inputs and its output has room for the products.
- **Inputs are taken when a run ends,** so nothing is lost if the machine is destroyed halfway, beyond the work. Choosing another recipe, or moving the machine to another vessel, loses the work done; saves keep it.
- **Its contents are its own.** Crafting by hand, building and extraction neither take from a machine's inventories nor put anything into them.

| Machine | Recipe | Work |
|---|---|---|
| Press | 4 white metal shards → 1 white metal case | 3 kJ |
| Lathe | 3 white metal shards → 1 white metal gear | 4 kJ |
| Lathe | 1 white metal shards → 2 white metal bearings | 3 kJ |

Each machine is built from 24 shards with building tools. The excavator takes 40 shards, 2 gears, 4 bearings and a case; the windmill 60 wood sticks, 80 plant fiber, 2 gears and 4 bearings. The gearboxes are made of gears, bearings and cases instead of shards.

Planned:

- **Automatic machines,** such as a mill, need only power and no operator. The first is the [excavator](natural_resources.md#extraction), which needs no inputs; the [windmill](simulation.md#wind) can drive it. Decided 2027-01-01: they take inputs only from their own staging inventory, which characters refill, and never from storage nearby. Products go to their own output inventory.
- **Substances.** Recipes may also take and give liquids, gases and powders by mass ([inventory.md](inventory.md#substances-in-container-items-plan)).

## Staging inventory

Decided 2027-01-01. A crafting table or crafting machine, manned or unmanned, has a staging inventory. Its main purpose is choosing inputs: when several stacks would do, such as ingots of different alloys or quality, the player puts the ones to use there. It also stores things like a chest.

Built for the press and the lathe: a part with a `crafting_machine` module has two inventories, Staging and Output. Automatic machines, and staging at crafting tables, are not built. Proposed:

- **Only staged items are used.** When several staged stacks fit one input, the first in the inventory goes first, so the player orders them. Staged items the recipe does not need stay untouched.
- **Output is separate,** so a product is never taken as an input by accident.
- **Without a staging inventory (not built: batches are taken in the order they lie),** by hand or building in place, the lowest quality that meets the recipe is taken first.

**Open: reworking crafting.** Recipes will need to check whether an input is valid beyond its item and count, and inputs will affect the product. How is not designed yet; the staging inventory is where a player would see why an input is refused and what the product would be.

## First material chain

Built. The raw materials come from [natural_resources.md](natural_resources.md#sources-of-the-first-chain).

| Step | Where | Gives |
|---|---|---|
| Pick up from the ground with bare hands | Loose stones | Stone |
| Snap off with bare hands | Standing trees | Wood stick and plant fiber in turn |
| 1 stone, 2 plant fiber, 1 wood stick | By hand | Stone shovel or stone pickaxe |
| 1 stone, 1 plant fiber, 1 wood stick | By hand | Stone spear |
| Dig with a stone shovel | White metal gravel | White metal ore |
| Dig with a stone pickaxe | Coal deposit | Coal |
| 30 stones | By hand | Furnace, a part |
| 2 white metal ore, 1 coal | Furnace | 1 white metal shards |
| 2 or 3 white metal shards, 1 plant fiber, 1 wood stick | By hand | Crude white metal spear, shovel, pickaxe or axe |
| 1 stone, 2 plant fiber, 1 wood stick | By hand | Stone axe |
| 6, 3 or 12 plant fiber | By hand | Belt, pouch or basket |
| 3 plant fiber, 1 wood stick | By hand | Belt holster |
| 4 plant fiber, 1 wood stick | By hand | Back sling, worn on the back, whose holster takes a shovel or spear |
| 20 plant fiber, 2 wood stick | By hand | Backpack of 35 L, worn on the back, whose holster takes a shovel or spear |
| 1 stone, 1 plant fiber, 1 wood stick | By hand | Stone hammer, which repairs damaged parts ([roadmap.md](roadmap.md#damage)) |

Spears have no use until there is combat. Axes fell trees and cut them up into wood chunks ([natural_resources.md](natural_resources.md#felling-and-cutting-up)), which nothing uses yet. Tools work from the main hand, so a stone shovel needs a 2 m holster, on the backpack or a body harness, to be at hand ([inventory.md](inventory.md#holding)). The furnace is too big for any inventory, so it is built in place from 30 stones in build mode ([construction.md](construction.md#building-from-materials)).

- **Wood (planned).** Felled trunks, or the wood chunks cut from them, sawn into planks by hand with building tools, or at a sawbench.

## Smelting and slag

Built 2027-01-02.

- **Inputs by contained mass.** An input with `contains` names a component and a mass instead of a count: the recipe takes whole items until they hold that much. Crafting lists such an input in kilograms (White metal ore with 1.60/2.00 kg white metal).
- **White metal shards** are smelted four at a time (2 kg) from ore holding 2 kg of white metal and coal holding 1.4 kg of coal. The poorest ore and coal take 8 and 4, as many as before grades; the richest 4 and 3.
- **The metal keeps its impurities.** Every metal in the ore goes into the shards by its share, which decides their [alloy](#alloys). Stone does not.
- **Rocky slag** is the stone of the ore and the ash of the coal, in whole kilograms. It is a better building material than loose stones: a furnace takes 20 instead of 30, a foundation 40 instead of 60.
- **Metal slag** is the metal that did not fit into the shards, in whole half kilograms, so mostly rich or impure ore leaves some. Its composition is not tracked. One metal slag and one rocky slag make two **flux** by hand.
- **Flux** is a smelting agent: shards smelted with one flux need half the coal.
- **Rounding down loses the rest,** as does ore beyond the 2 kg. Smelting never makes mass.
- **Separating first (planned).** Crushing and washing ore before smelting leaves its stone as rocky slag and gives a purer ore.

## Metal shapes (plan)

Metal comes in shapes, each its own item:

| Shape | Use |
|---|---|
| shards | The crudest: irregular, blade-like bits from a primitive furnace, for crude tools |
| fittings | Parts of box-like dimensions |
| sheets, plates | Panels, hulls, armour |
| powders, pellets | Pressing, printing, alloying |
| ingots | A refined intermediate for later processes |
| sponge | Like ingots, for some metals |

- **Some metals have no crude shapes.** Advanced metals and alloys skip shards.
- **Smelting alloys ignores shape.** Any shape of the input metals goes in.
- **Crafting asks for a shape and a performance.** A recipe names the shape it needs and a performance its input must meet. Input that exceeds it lets the recipe use less material, so the part is lighter. Performance will come from the [alloy](#alloys); today a recipe names an item and a count or a contained mass.

## Alloys

Decided 2027-01-01, except where marked proposed. The tree judging composition, the qualities it gives and blending by recipes are built; forming conditions, heat treatment, recipes asking for an alloy, recycling and separating metals are not. Molten metal is a mixture like any other ([simulation.md](simulation.md#fluids-plan)). Formed into a shape, it keeps its composition and gets an alloy type.

- **Identity tree.** Each alloy is a record naming its parent, as biomes do, and the rules on the edge from it. Starting from the root, impure metal, the pick descends to a child whose rules all hold and stops where none do. Scrap is metal that stays at the root.
- **Rules** are ranges, each of one component's share or one **forming condition**, such as peak temperature, cooling rate, pressure or grain size. Both are judged together, so heat treatment and nanomaterials are further edges of the same tree. Example: impure metal → white metal (white metal at least 70%) → white bronze (red metal 5 to 15%) → quenched white bronze (cooling rate above a limit).
- **Forming conditions** come from the process that formed the metal. A simple machine may give fixed ones from its record (proposed), so the tree does not wait for simulated cooling.
- **The type is fixed once determined.** It is stored with the item, and storing, moving or cold shaping never changes it.
- **Heat treatment resumes from the current node; resmelting starts from the root.** Heat treatment judges the unchanged composition under its new conditions, but only against the children of the alloy's current type, so it can only go deeper or change nothing. Rules already passed are not checked again: tempering a quenched alloy, which cools slowly, does not undo the quench. Going back up takes resmelting.
- **Overlapping siblings (proposed).** Compiling the game data refuses siblings of one data patch whose ranges can all hold at once; between data patches the later loaded wins.
- **Properties.** Each alloy has a hardness, a toughness and a lightness from 0 to 1, pure white metal having 0.5 of each. Each rule has an ideal share: there the alloy has its own properties, and toward the edges of the range they fall back to its parent's, by the rule furthest from its ideal. So nothing jumps at the edge of a range. They become the [qualities](mixtures.md#qualities) of what is made from the metal.
- **Vanilla (built).** Impure metal is the root (0.3 hardness, 0.3 toughness). White metal is at least 70% white metal, best pure (0.5, 0.5). White bronze is white metal with 5 to 18% red metal, best at 10% (0.8, 0.6), and slightly heavier.
- **Forming quality (proposed).** Forming conditions are judged once and not stored, since a later heat treatment has different ones: the item keeps the lowest closeness among the forming rules it has passed, while that of its composition is computed from the stored shares.
- **One item per shape.** An ingot or sheet is one item for every alloy; its composition is saved with it ([mixtures.md](mixtures.md#tags-facts-and-effects)). A product's shares are rounded to 1%. Composition alone decides the type so far, so the type is computed; it will be stored with its forming quality once forming conditions exist.
- **Stacks.** Only equal batches stack in the data. The inventory window folds the batches of one item into a row, which expands on a click.
- **Recipes** may name any point of the tree, which accepts every alloy below it.
- **Recycling.** Everything made of metal, parts included, keeps the blended composition of the metal in it, and melting it returns that. The effects of forming are lost, so a melted nanomaterial is only its metals again. Mixed scrap dilutes good metal, so sorting pays. A melt that fits no alloy stays at the root as scrap, which has the root's poor performance.
- **Separating metals.** Acids and other processes take mixed metal apart again, so scrap is never a dead end. Proposed: an acid is a component whose reactions ([simulation.md](simulation.md#fluids-plan)) dissolve some metals and leave others solid, and a further reaction recovers the dissolved metal.
- **Products assembled from several alloys (later).** Simple products such as an axe do not track which alloy each piece is made of. Complex parts such as an engine are made from smaller component items: bearings, cases, gears, magnetos and cables. How the alloys of components affect the finished part is left for later.

## Order of work

These steps come next on the [roadmap](roadmap.md#stages), before damage.

1. **The recipe catalog**, its editor view, and a craft command checked by the authority (built).
2. **By hand and tool environments**, with a recipe list in the inventory window (built).
3. **Part environments**: the furnace and the first material chain (built). Then the crafting table, the press and the 3D printer, which wait for the machine stratum (R7 to R10).
