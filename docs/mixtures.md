# Mixtures and qualities

What things are made of: mixture components, the grades of natural deposits, and what an item or part instance saves about itself. How liquids flow, separate and boil is in [simulation.md](simulation.md#fluids-plan); how metal becomes an alloy is in [crafting.md](crafting.md#alloys). Decided 2027-01-02. Built unless marked planned.

## Mixture components

A **mixture component** (`mixture_components.json`, `gameplay/mixture.hpp`) is a substance a mixture can contain. Anything made of several is a composition: the share of each component by mass. Ore, coal, metal and, later, every liquid are compositions; "diesel" or "brine" is never a record.

A record has a name and a **family**:

| Family | Meaning | Vanilla |
|---|---|---|
| metal | Kept by smelting; its shares decide the alloy | White metal, red metal |
| slag | Left behind by smelting | Stone |
| solid | Never melts; burns away in a furnace | Coal |
| watery, oily | Liquids of one family mix, of different families never do | None yet (planned) |

Records gain densities, boiling points and [component modules](simulation.md#component-modules-plan) together with the systems that read them.

## Tags, facts and effects

- **Tags are modules on records.** That something is fuel, poison or a digging tool is written on its component or item record. Instances never save tags: a bottle of cooking oil is fuel because cooking oil is, and a saved copy would be wrong as soon as the contents mix or the game data changes.
- **Facts are saved with the instance** (`item_material`): its composition and its qualities. They are made when it is extracted or crafted and never change by being stored, moved or built.
- **Effects are computed** from the record and the facts when they are needed.
- **Nothing extra for plain items.** An instance without a composition has its record's `composition`. What is made of exactly what its record says saves none, so it stacks with those that never said.
- **Coatings (planned).** A special effect on one item, such as a poisoned blade, is a substance and its mass saved with it. The effect again comes from the substance's record.

An item in an inventory keeps its facts in `item_traits` ([inventory.md](inventory.md#terms)), a built part in its `structure_part`. Building a stored part, detaching it and picking it up carry them over, so a good engine stays good. A client's build command never says what a part is made of: the authority sets it from the materials paid. Free construction gives a neutral part.

## Qualities

Every item or part with a `use` on its record has the same three qualities, from 0 to 100. 50 is neutral and gives exactly the record's figures. 100 is the best for all three.

| Quality | Meaning | Effect from 0 to 100 |
|---|---|---|
| Power | What a blade or machine is for: a blade's damage, an engine's force, the load a shaft part carries | 0.5 to 1.5 times |
| Durability | How well it resists wear and damage | 0.5 to 1.5 times |
| Lightness | The lighter the better | 1.25 to 0.75 times the mass |

They are saved as hundredths rather than as final figures, so rebalancing a record reaches items that already exist.

- **From the metal.** An alloy has a hardness, a toughness and a lightness. A blade cuts by its hardness and lasts by its toughness; a machine carries load by its toughness and resists wear by its hardness. The record's `use`, blade or machine, says which applies.
- **From component items.** A gearbox is made of gears, bearings and cases, which have qualities of their own. A product's qualities are the average of its inputs by mass: raw metal is blended and judged as one alloy, component items count with their own qualities, and everything else, such as sticks and fiber, does not count.
- **What power does now.** Digging tools work faster, an axe does more work a stroke and a hammer repairs more; thrusters push harder; gearboxes and springs carry more torque before they wear.
- **What durability does now.** A part takes that many times less damage from hits and overload. Tools do not wear out yet, so theirs is shown but does nothing (planned). Pipes, cables and shafts are not items and have no qualities.
- **What lightness does now.** It scales the mass of the item and of the built part, which its vessel feels.

## Deposit grades

Every deposit has two qualities, drawn from its resource's record with the world seed, so neither is saved:

- **Purity** is its composition. Each listed component draws a share from its range in steps of 5%, and a remainder, such as stone, makes up the rest.
- **Ease of extraction** multiplies how fast anything extracts from it: hands, tools, excavators and core drills. It does not change how much the deposit holds.

| Resource | Composition | Ease |
|---|---|---|
| White metal ore | White metal 25 to 60%, red metal 0 to 10%, the rest stone | 1 to 2 |
| Coal | Coal 70 to 95%, the rest stone | 1 to 2 |
| Loose stones | All stone | 1 |

- **All units of one deposit are equal,** so they stack. Units of different deposits are batches, which the inventory window folds into one row ([inventory.md](inventory.md#interaction-and-window)).
- **The grade shows before digging:** on the deposit's [marker](main.md#markers) as the share of what it is dug for and its ease, and in full on the interaction panel.
- **Recipes ask for a mass of a component,** not a number of ores, so rich ore goes further ([crafting.md](crafting.md#smelting-and-slag)). The poorest ore and coal yield what every ore yielded before grades.
- **Impurities are not only bad.** The red metal in some ore gives white bronze, which is harder than white metal, so the purest deposit is not always the best one. Mixing ores of several deposits tunes the alloy.

## Natural liquids (planned)

| Source | Composition | Where | Taken with |
|---|---|---|---|
| Aquifer | Fresh water to strong brine: water and table salt | Underground cores; fresher where the ground above is humid | Well pump |
| Oil field | Light oil 25 to 50%, heavy oil 25 to 45%, the rest water with silver salt | Underground cores | Well pump |
| Dark brine | Water and dark salt | Rare, deep cores | Well pump |
| Seep | The same as the core below it | The surface straight above a liquid core | Bottle, slowly |
| Ice | Nearly pure water | Snow biome, as a finite deposit | Pickaxe, then melted |
| Plants | Cooking oil; sap with sugar | Trees, later crops | Press or tap |

- **First components:** water, ethanol, methanol, table salt, silver salt, dark salt and sugar are watery or dissolve in water; light oil, heavy oil and cooking oil are oily.
- **A liquid core is a deposit resource like the others,** with a composition and an ease, which never runs out. A core drill does not work on it, nor a well pump on ore.
- **A seep belongs to its core** and has no placement of its own, so finding a seep on the surface finds the field below.
- **A well pump** is the liquid counterpart of the excavator: its shaft's work brings up the core's composition, faster with its ease.
- **Order.** Aquifers, oil fields and the well pump come with tanks and pipes, without temperature; seeps with bottles; ice with heat; plants with the press's food recipes.

## Code

- `gameplay/mixture.hpp` has the components, compositions, qualities and the alloy tree. Shares are integers in thousandths adding up to 1000, sorted by component, so equal mixtures compare equal and Windows and Linux agree.
- `blended_material` and `recipe_makes` (`gameplay/crafting.hpp`) turn the items a recipe took into what it gives. Crafting by hand, machines and building in place all go through them.
- The headless run checks smelting at several grades, the alloys along the share of red metal, and a pickaxe and a built part keeping their materials through a save.
