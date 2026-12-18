# Tile16 workspace for agents

Agents building or auditing overworld maps should use one workspace packet
instead of stitching inventory, reuse audit, terrain labels, biome recipes, and
scratch brushes by hand. This document is the **only** agent content-planning
contract for Tile16 / sheet work — do not invent a parallel catalog.

For a single Tile16 / sheet / object / CHR / overlay identity card (hard stops,
consumers, grounded examples), see
[`game-primitives-agents.md`](game-primitives-agents.md) (`z3ed game-primitive`).

Campaign scratch artifacts (Abyss reclaim example) live under yaze
`.context/scratchpad/tile16-content-campaign/` (workspace JSON, remaps on a
disposable ROM, sheet gates, scratch brushes, terrain catalog).

## Canonical flow

1. Inspect the target map:

   ```sh
   z3ed overworld-tile16-workspace --rom game.sfc --map 0x58 \
     --project-context game.yaze --include-biome --include-scratch \
     --scratch path/to/scratch_sets.json --json
   ```

2. Prefer existing material-tagged tiles (`material_tags`), reviewed terrain
   labels (`terrain_review_state: reviewed`), biome catalog fills/edges, and
   scratch pages whose `category` / `biome_id` / `tags` match the area.

3. Retire pixel duplicates with matching collision via
   `overworld-tile16-swap --mode remap` (or Inventory → Remap) before allocating
   new IDs. Do not remap when `same_tile_types` is false unless forced and
   collision impact is understood. Treat `$64` / `$65` and ASM-pinned IDs as
   protected.

4. Before editing a graphics sheet or Tile16, run
   `game-primitive --kind sheet|tile16 --id 0xNN --json` (or
   `gfx-sheet-workspace --sheet 0xNN` with `--include-tile16` /
   `--include-room-objects`). Abort on `hard_stops`. If
   `shared_sheet_domains` is greater than 1, that CHR feeds more than one of
   overworld, dungeon, sprites, and engine UI — fork CHR.

5. Only call `overworld-tile16-define` after the workspace reports no suitable
   reuse and free slots remain. Watch `allocation_pressure` / low
   `free_tile16_ids` on shared Special/LW banks (World-2 may still be inactive).

6. Always dry-run on a disposable ROM copy, then read back. Never write the
   Oracle edit ROM without an explicit write path and verification.

## Sources of truth

| Concern | Source |
|---|---|
| Bank ranges / hazards / pins | `abyss_tile16_catalog.json` + live inventory |
| Material tags (grass/dirt/sand/…) | Project `terrain_catalog_file` |
| Fill/edge recipes | `lyra_biome_catalog.json` |
| Pixel duplicates / role candidates | `overworld-tile16-reuse-audit` (folded into workspace) |
| Reviewed multi-tile brushes | Scratch pages / pattern book |

Do not duplicate biome fills into the abyss catalog. Do not invent a parallel
tile list for agents.

## Editor loop

- Tile16 Inventory: filter by material tag or duplicates; Remap retireable
  members; edit material labels into the terrain catalog.
- Scratch: set page category / biome_id / tags; capture map selections (auto-tags
  from terrain when present); paint via Use as Brush with normal Undo.
- Edit Graphics from an overworld map prefers that map's OOSG window world.
