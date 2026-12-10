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

## Compare surviving action routes

Use an action graph when the designer has identified specific portal-to-portal actions and can declare their costs. Each arc names the action, required items and a trace reference. It supplies HP costs for green, blue and red mail in eighths of a heart, and magic costs for normal, half and quarter magic in native meter units. An optional `reach` object gives integer `distance`, `maximum` and a common `unit` of `pixels`, `tile8` or `tile16`. The input hash must match the loaded cartridge.

The checked-in Goron example covers the **upper west position in $89 through the peg gap in $88 to the $78 door** on the private parked-cart cartridge. Reproduce the cited geometry with the first command. The second command asks whether the supplied actions fit a depleted player's budget. Its zero HP and magic costs are modeling assumptions. The approach to that starting position and damage during play remain open.

```sh
z3ed dungeon-path-audit --rom="$cart" --rooms=0x78,0x88,0x89 \
  '--from=0x89:door_W_pos0_0x00(2,15)' '--to=0x78:door_S_pos7_0x00(30,58)' \
  --kit=foot --without=hammer,feather,cart --format=json

graph=docs/public/reference/examples/goron-upper-approach.actions.json
z3ed dungeon-path-audit --rom="$cart" --action-graph="$graph" \
  --from=89-upper-west --to=78-south-door --kit=foot --hp=1 --magic=0 --format=json

z3ed dungeon-path-audit --rom="$cart" --action-graph="$graph" \
  --from=89-upper-west --to=78-south-door \
  --entry-profiles="$oracle/Data/qa/dungeon_entry_profiles.json" --entry-stop=D6 \
  --scenario=typical --optional-items=blue_mail,half_magic --without=hammer --format=json
```

The search returns one ordered witness for each nondominated remaining HP and magic pair. An action that spends all current HP is lethal. Spending the last magic unit is allowed. Each witness reports per-step costs, the final resources and its citations. A zero-cost cycle cannot produce a second witness with the same budget. When no declared path survives, the result is `unknown_no_feasible_declared_route`; the graph also lists unmodeled mechanics and arcs blocked at the explored states.

Profile scenarios use the catalog's minimum current HP and magic for `low`, full reference hearts and midpoint magic for `typical`, and full maximum hearts and magic for `high`. These are sensitivity cases. Optional pickups require explicit selection. The highest carried mail and magic upgrade apply by default. Use `--mail` and `--magic-upgrade` to choose a lower carried tier. Withheld inventory and items earned inside the dungeon are excluded from the starting kit.
