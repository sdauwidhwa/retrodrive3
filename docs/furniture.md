# Furniture

Status: part storage and crates as parts are built ([Order of work](#order-of-work), steps 1 and 2), and so are loose items and packing a loose part by picking it up (part of step 5); the rest is design only. Until furniture records say which parts may be detached, any part may be attached and detached.

Furniture is anything that can be attached to a vessel or a building, and also moved around: crates, chairs, tables, lockers, lamps, a stove. A folding table can be attached in a cabin, detached and carried out by hand, set on the ground for a picnic, then folded into a backpack.

## One object, four forms

A piece of furniture keeps one identity, its contents and its condition through every form:

| Form | What it is | Simulated as |
|---|---|---|
| Attached | Welded to a vessel or a building | A part in the structure's layout; part of that rigid body |
| Loose | Resting on a deck, the ground or a table, pushed and carried by vessels | A one-part vessel |
| Held | In a character's hands | Attached to the character; counts toward its mass; in no inventory |
| Packed | Stored in an inventory big enough, such as a crate, folded if its record has a folded form | A part stack ([construction.md](construction.md#assembled-parts)) |

- **Transitions** are commands checked by the authority:
  - attach (built): loose to attached, by the weld rules: contact, clearance, part limit; its vessel merges into the structure. The client squares it up against the face nearest it, and the authority accepts a pose within 0.5 m and 45° of where it stands;
  - detach (built): attached to loose, taken off as a one-part vessel at the part's pose and with its structure's velocity at that point;
  - pick up and put down: loose to held and back;
  - pack and unpack: held or loose to packed and back. Picking up a loose part as its item with what it holds, and dropping that item, are built ([inventory.md](inventory.md#loose-items)).
- **The loose and packed forms are not furniture's alone.** Any part can be detached, loose or stored, and any part or item record can have a folded form ([construction.md](construction.md#assembled-parts)). Detaching furniture is detaching with detached parts allowed to fall loose ([construction.md](construction.md#assembled-parts)). What furniture adds is the held form and being detached in everyday use.
- **Furniture kinds are part records** with an extra `furniture` block that says which forms they allow: whether they can be detached and how many hands carry them (one, two, or a lifter, see [gameplay_colony_jobs.md](gameplay_colony_jobs.md)). Shape, mass, look and modules come from the part record in every form.
- **Modules work in every form where they make sense.** A crate's storage holds the same items attached, loose or held. A chair's seat works attached or loose. A stove may require being attached. Each module says which forms it works in.
- **Loose objects with interactions are one-part vessels.** A loose part or piece of furniture is a vessel of that one part, so its modules work loose as they do attached, and it is carried, grouped, saved and sent as any vessel. The crate is a part and the `cargo_crate` actor is gone. The world's vessel limit is 4096 by default. A vessel spawned inside a compartment starts with the compartment's velocity at that point.
- **Items stay items.** Items that exist only for crafting are not parts: dropped, they lie in a loose items vessel, a one-part vessel of an engine part that only holds them ([inventory.md](inventory.md#loose-items)).
- **Buildings** are vessels with a foundation part ([construction.md](construction.md#starting-vessels-and-buildings)). Attaching furniture to a house is the same command as attaching it to a vessel. Furniture set on the ground for a picnic is loose, not attached.

## Storage

- **Storage is a part module.** A `gameplay container` module lists inventories, as `actors.json` does for characters. Attached furniture and other parts, such as cargo bays and machine input and output buffers, use the same module.
- **Contents stay through every form.** Attaching, detaching, picking up and putting down never move items.
- **No dismantling with contents.** Removing furniture from the world, as by Del in build mode, is refused while it holds anything: the contents may be larger than the furniture itself and have nowhere to go. Detaching is allowed with contents, so players can push and carry a full crate around.
- **Folding** follows the existing container item rules: a folded container can't hold anything, so only empty furniture folds. Unfolded, it can be stored with its contents in an inventory big enough.
- **Mass.** Contents count toward the mass of whatever holds the furniture: the vessel or building when fixed, the loose body, or the character carrying it.

### Fill steps

What a container holds is never drawn: drawing the contents' own models would risk showing something other than what is really there, and clipping through the container. Instead a gameplay container module may list `fill_steps` (built), each a `fill` fraction of its capacity and pieces drawn in place of the part's own while it holds anything and at least that fraction; the last step reached is drawn. A step only changes drawing: collision and mass keep the part's pieces. Parts with parameters have none, as fixed pieces would not follow them.

The basket is an open box of woven walls, and its one step, at 0, adds a cap, so a basket holding anything shows closed. Any container can do the same, and finer steps (such as 50 % and 80 %) need no code.

## Damage (planned with the damage system)

- **Containers leak before they fail.** Damage first opens breaches: a damaged container spills contents through them, as loose items near it, at a rate growing with the damage. Tanks leak fluid the same way ([simulation.md](simulation.md#fluids-plan)).
- **Disintegration is slow.** Furniture with storage loses structural integrity at a capped rate, set per kind in data, however hard it is hit, so its contents have time to spread out before it breaks apart. When it does, what remains spills as loose items.
- **Damage stays with the object** through every form, like its contents.

## Order of work

Stages refer to [roadmap.md](roadmap.md): steps 1 and 2 are R5, steps 3 to 5 are R14 (after characters at work, R13), step 6 is R6, step 7 is R15.

1. **Part storage (built).** The gameplay container module on parts, container addressing by structure and part, saves and the wire, the inventory window on fixed parts, and contents counting toward vessel mass.
2. **Crates as parts (built).** A crate part kind, loose as a one-part vessel in place of the `cargo_crate` actor; attach and detach commands merging its vessel into a structure and taking it off as its own; dismantling refused while it holds anything, and detaching while it would cut its vessel in two.
3. **Loose furniture.** Chairs and tables, loose as one-part vessels.
4. **Held form.** Carrying by hand, with the character action state machine ([inventory.md](inventory.md#requirements-not-built-yet)).
5. **Packed form and loose items.** Dropped items as loose items and picking up a loose part as its item are built; folding furniture, and packing it with its contents, are not.
6. **Damage.** Breaches, leaking and capped disintegration, with the damage system.
7. **Buildings.** Attaching furniture to buildings ([construction.md](construction.md#starting-vessels-and-buildings)).

## Open questions

- Who may detach or carry off furniture attached to someone else's vessel or house.
- How carrying something heavy slows a character, and when it takes two.
