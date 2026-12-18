# Game primitive cards for agents

One facade over existing indexes — same rule as `BuildGfxSheetConsumerReport`.
Do **not** invent a parallel primitive database.

Tile16 / sheet content planning still follows
[`tile16-workspace-agents.md`](tile16-workspace-agents.md). This document is the
lookup contract for a single grounded card before editing any primitive.

## Command

```sh
z3ed game-primitive --kind <tile16|sheet|chr|object|sprite|palette|overlay> \
  --id <hex> [--chr 0-63] [--map <hex>] [--room <hex>] [--world lw|dw|special] \
  [--include-tile16] [--include-room-objects] [--full-consumers] \
  [--examples path/to/examples.json] --json
```

Domain API: `zelda3::BuildGamePrimitiveCard` in
`src/zelda3/game_primitive_card.h`.

Grounded citations (optional merge):
[`primitives/examples.json`](primitives/examples.json).

## Card schema

Every kind emits the same top-level shape:

| Field | Meaning |
|---|---|
| `kind`, `id`, `label` | Identity |
| `safe_to_edit` | `false` when any hard stop fires |
| `hard_stops[]` | Machine strings: `tile_type_64`, `tile_type_65`, `pin_asm`, `pin_overlay`, `shared_sheet_domains`, `sheet_risk_unknown`, `engine_loaded`, `reserved_sheet`, `japanese_gfx_tables`, `world2_inactive`, `verify_profile_fingerprint`, `overlay_usage_unverified`, … |
| `consumers[]` | Sheet-consumer rows; default sample of 24 with rare kinds kept. `--full-consumers` emits the complete list. |
| `consumer_count` / `consumer_counts` / `consumers_truncated` | Full totals even when the sample is truncated |
| `collision` / `interaction` | Kind-specific object (may be empty) |
| `examples[]` | `{map_or_room, rect_or_pos, artifact_path, note}` |
| `sources[]` | Indexes joined (`tile16_inventory`, `gfx_sheet_consumers`, …) |

## Agent contract

1. Run `z3ed game-primitive --kind … --id … --json` before editing.
2. Abort if any `hard_stops` fire unless scawful explicitly overrides.
   `world2_inactive` applies to Special/World-2 maps while the World-2 Tile16
   bank is inactive. Object cards need `--room` to join that room's blockset
   sheets; otherwise `sheet_risk_unknown` fires.
3. Prefer `examples[]` / scratch brushes over defining new IDs.
4. For sheets with `shared_sheet_domains > 1`, fork CHR (existing sheet-workspace rule).

## Kind cheat sheet

| Kind | Joins |
|---|---|
| `tile16` | inventory, terrain tags, pins, overlay users, collision categories + `standable` |
| `sheet` | `BuildGfxSheetConsumerReport` (+ optional Tile16 / room objects) |
| `chr` | `SheetChrUsage` for `(sheet, local_chr)` → Tile16 + maps |
| `object` | `ObjectParser` draw info + liftable role |
| `sprite` | spriteset / OW / room sprite usage |
| `palette` | map palette context + fingerprint soft stop |
| `overlay` | overlay stream → Tile16 users; pin refuse |
