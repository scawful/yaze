# Dungeon validation for editors and agents

Start with a player action. For a proposed door, identify where Link stands before it and where he should land. For a key or item gate, name the reward or the room the player should be unable to reach before earning the item. Use a compiled cartridge for engine behavior, the open document for placement feedback, and the controller recording for what actually happened.

## Placement and room inspection

| Question | Native entry point | Evidence |
| --- | --- | --- |
| Where does this stair lead? | `dungeon-describe-room --room=0xCC`; Workbench → Warps & Stairs → Find, Target, Open | The selected object's engine slot, raw destination, effective target and dispatcher. The detailed CLI view adds `--include-staircase-resolution`. A return trip is a separate transition. |
| Can I put this door here? | `dungeon-place-door --room=0x57 --dir=west --type=0x00 --list-positions --access-door=0`; editor door placement and nudge | Per-slot occupants, fixed-layout ceiling checks and pre-edit 2×2 Link approach from the nominated existing door. The receiving-room landing is unverified. Special exits can require a different engine handler. |
| Which object owns this stair mouth? | `dungeon-wall-profile --room=0x061 --tile=10,20 --contact-library=FILE --no-usage-scan`; Wall Kit Studio | The measured family, donor, expected and final object on each background at the selected cell. Oracle supplies `Scripts/Rooms/data/dungeon_contact_library.json`. A changed order, unknown assembly or uncovered cell gets its own result. |
| What forms the floor, ceiling or background? | `dungeon-describe-room --include-relationships`, `dungeon-room-header`, `dungeon-object-extents`, `dungeon-tile8-catalog` | Floor selectors, layout, BG mode, layer, geometry and cell ownership. Supply the actual graphics entrance to the renderer for a visual review. |
| What does a custom object or room tag do? | `dungeon-list-expanded-objects --objects-json=FILE --project-root=PATH`, `dungeon-list-expanded-doors`, `dungeon-room-states`, `dungeon-design-audit` | Compiled entries and optional authoring metadata, named states, known ceiling bounds and tag conflicts. A room header alone cannot establish an arbitrary ASM handler's effects on re-entry. |

Pass `--rom=FILE --format=json` to ROM queries. `z3ed --export-schemas` exposes the arguments available to agents. Named portals use the Tile8 coordinates and exact identifier returned by the path audit.

## Player kit and bypasses

Oracle supplies `Data/qa/dungeon_entry_profiles.json`. Choose D1–D8, S1–S3 or FORT. Each profile describes entry inventory, optional pickups, items earned inside, low/reference/high heart capacity, minimum current HP, meter range, mail and magic tiers. The reference capacities come from the campaign's stop-save expectations. The surrounding capacity range is an authored sensitivity test. A depleted player and a player with optional upgrades can face quite different costs in the same room.

```sh
z3ed dungeon-fun-score --rom="$cart" --route=98,97,98,89,88,78 \
  --registry="$oracle/Data/qa/oracle_sprite_registry.json" \
  --entry-profiles="$oracle/Data/qa/dungeon_entry_profiles.json" --entry-stop=D6 \
  --route-plan="$oracle/Data/routes/d6_goron_mines.json" --format=json

z3ed dungeon-path-audit --rom="$cart" --rooms=0x78,0x88,0x89 \
  '--from=0x89:door_W_pos0_0x00(2,15)' '--to=0x78:door_S_pos7_0x00(30,58)' \
  --kit=foot --without=hammer,feather,cart --format=json
```

The first report keeps every supplied visit, including returns. Inspect `entry_profile.incoming_hits` for each mail's peak single hit and the HP needed to survive it. HP is measured in eighths of a heart. `resource_budgets` gives available uses of explicitly modeled actions when the required item is present. The Heavy Sword's fourth additional revolution caps a single spin even with a full meter. Its half- and quarter-magic costs are identical. These scenarios do not establish the HP lost to an actual fight.

The second query withholds the Hammer and finds candidate movement through a particular approach. Repeat from the real entrance, then with its actual kit. Use `--entry-profiles=FILE --entry-stop=D6` in place of `--kit` for the expected entry inventory. `--allow-cart` permits boarding where the graph supplies a cart. A modeled walk to a chest approach can still leave the chest locked. Inspect omitted mechanics and scope before treating an absent route as a design guarantee. Key spending and recorded D4 assertions have separate entry points. [Route assertions and Small Key spending](dungeon-route-assertions.md)

## Compare designs

In Fun & Difficulty → Route pacing, enter the visited rooms in order. Measure the route, keep a baseline, edit and measure again. Dungeon entry kit loads the same project profiles as the CLI. Open a route plan to see authored interactions, evidence and reference comparisons beside the room. For a saved pair of cartridges, add `--baseline-rom=FILE` to `dungeon-fun-score --route=...`. The report includes both ROM hashes and changes by visit index.

The Goron firing-floor example compares the same player decision against a bank shot in Moonlit Grotto, tracking a magnetic ball in Explorer's Crypt, and a ranged crystal switch in Tower of Hera. It also includes the actual Goron review. Try it with `--route=D7,C8,D7` and `--route-plan=docs/public/reference/examples/goron-firing-floor.route.json`. A visible aiming mark can improve the shot while combat counts stay identical. Use the cited question and native camera frames to judge that change. [Loadable reference plan](examples/goron-firing-floor.route.json)
