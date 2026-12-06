# Shared domain writers: one save path for yaze and z3ed

Status: ACTIVE
Owner: `ai-infra-architect` (z3ed side), `zelda3-hacking-expert` (domain writers)
Created: 2026-12-06
Next Review: 2027-01-06

This note applies [refactor guardrail 3](refactor-quality-guardrails.md#3-domain-mutations-live-in-services)
to hack-specific ROM data. If a hack feature (Oracle of Secrets, ZSCustomOverworld,
expanded tables) can be saved from a yaze editor, z3ed must save it through
the same code. If the two paths differ, the feature can work in one tool and
fail or corrupt data in the other.

## The rule

A save has four steps. Only the first and last differ between yaze and z3ed:

| Step | Lives in | yaze | z3ed |
|---|---|---|---|
| 1. Collect edits | caller | editor state, dirty flags, undo | command flags, JSON input |
| 2. Plan bytes | `src/zelda3/` or `src/core/` | shared | shared |
| 3. Check policy | `core::EvaluateManifestWrites`, domain validators | shared | shared |
| 4. Commit bytes | `rom::ApplyPlannedWrites` | shared | shared |
| 5. Report and persist | caller | toast, Save Anyway popup, coordinated File > Save | JSON fields, `SaveToFile` with backup and readback |

- **Plan** returns `std::vector<rom::PlannedWrite>` (or a typed plan that can
  produce one) without touching the ROM. Encoding, capacity checks,
  address math, and format selection (v2 vs legacy, expanded vs vanilla)
  belong here.
- **Check** takes the plan's PC ranges and the project's manifest and write
  policy. `core::ManifestWriteDecision` returns whether the write is blocked
  or should warn. Each caller only chooses how to tell the user.
- **Commit** goes through `rom::ApplyPlannedWrites`, never a hand-written
  `if (IsNativeSpecialOverworldLayout(...)) CommitNativeNonOverworldImage(...)
  else WriteVector(...)` branch. Native Lyra layouts refuse `Rom::Write*`, so
  a writer that leaves out that branch fails on Oracle ROMs. Oracle's edit ROM
  reports `overworld_format: special_overworld_native`.

Code in `src/app/editor/` may hold only steps 1 and 5. If you find byte
layout, address math, a format choice, or a commit branch inside an editor
class, move it down before adding a z3ed command that needs it.

## Done so far

| Commit | What changed |
|---|---|
| `723496863` | Added `rom::ApplyPlannedWrites`. The message editor, `WriteExpandedTextData` and `ApplyVanillaMessageSavePlan` use it. **Fixes:** `z3ed message-write --range expanded` and `message-import-bundle --apply` failed on native layouts. One expanded-bank encoder (`BuildExpandedMessageBankImage`) replaces three copies. |
| `b21daf188` | Added `core::EvaluateManifestWrites`, `FormatWriteConflict`, `FormatWriteConflictSummary` and `RefusesExpandedMessageRomWrite`. The editor validator and z3ed's message preflights decide through them. |

## Backlog

Ranked by user impact. "Verified" means the claim was checked in source on
2026-12-06; the rest come from an inventory pass and still need a read before
work starts.

| # | Gap | Evidence | Size | Notes |
|---|---|---|---|---|
| 1 | z3ed applies the manifest guard only when `--manifest` is passed. The GUI always uses the project's manifest. `apply-object-plan` is the only command that falls back to the project. | Verified: `dungeon_edit_commands.cc` `LoadStreamSaveManifestContext`, fallback near `:2414` | S code, M review | **Behavior change** for every `z3ed --write` lane. Needs scawful's decision before landing (see below). |
| 2 | 40 call sites (2026-12-06) test `IsNativeSpecialOverworldLayout`; many are hand-written native/generic commit branches | `grep -rn 'IsNativeSpecialOverworldLayout(.*InspectLyraLayout' src` | M | Move each to `ApplyPlannedWrites`. Start with zelda3 writers whose native branch lives in the editor: `zelda3::SaveDungeonMaps` (branch in `screen_editor.cc`), `chest_io.cc`, `dungeon_map.cc`. |
| 3 | Water-fill table format: the GUI picks v2 from `!ENABLE_WATER_FILL_V2`. z3ed's `dungeon-import-water-fill-json` always writes legacy. | Verified: `dungeon_collision_commands.cc` `WriteWaterFillTable(rom, zones)`; `dungeon_editor_v2_persistence.cc` | S | Add `zelda3::WaterFillFormatFor(const HackManifest&)`. Oracle currently names its flag `!ENABLE_WATER_FILL_16BIT_COUNT` (= 0), which yaze does not read; confirm the intended name with scawful. |
| 4 | Dungeon save planner (validate scope, write ranges, split-room $140-$14F block, `DungeonValidator`) lives in `DungeonEditorV2`. z3ed writes one domain per command and skips the validator and the split-room block. | Inventory: `dungeon_editor_v2_persistence.cc:733-1175` | L | Highest risk. Split into per-domain planners first. |
| 5 | ZSCustomOverworld property rules (which field needs which ASM version, music address math) and edit-time ROM writes live in `map_properties.cc`. z3ed edits only mosaic and gfx slot, and only on native ROMs. | Inventory: `map_properties.cc:84-252, 1088-1229` | M | Needs an overworld owner; overworld editor edits need scawful's OK. |
| 6 | Message model compiled twice (editor and `yaze_cli_core`, with an iOS duplicate-symbol workaround). z3ed includes `app/editor/message/*`. | Verified: `cli_core.cmake` iOS block | M (mechanical) | Move to `src/zelda3/message/` with forwarding headers. Touches about 40 includes. |
| 7 | Minecart track-table document and publish steps live in the panel; z3ed has collision write but no track-table write. | Inventory: `minecart_track_source.cc`, `minecart_track_editor_panel.cc:1681-1755` | M | |
| 8 | Project runtime setup (custom objects, catalogs) copied between `editor_manager_project_io.cc` and `cli/service/resources/command_context.cc`. The expanded-entity catalog search depth differs (4 vs 3). | Inventory | S | |
| 9 | Pot-item stream decoder and header-PC math repeated in CLI and editor. | Inventory | S | |
| 10 | z3ed has no writer for torches, blocks, pits, entrances, spawn points, or dungeon-map screens. | Inventory | per domain | Add after the matching planner is shared (#4). |

Checked and not a gap:

- **Diggable tiles.** `Overworld::SaveDiggableTiles` is deliberately a no-op.
  The old table addresses overlap ZSCustomOverworld v3 data, so diggable edits
  ship through the exported ASM patch.
- **Message charmap.** The editor encodes with a session-loaded charmap; it is
  not project data, so z3ed not reading it is not a parity gap.

## Decision needed (backlog #1)

z3ed's write commands either:

1. **Default to the project manifest guard.** Use `--manifest` when given,
   otherwise the loaded project's manifest and `write_policy`. Same safety as
   the GUI; may newly block writes that Oracle lanes rely on today.
2. **Keep opt-in.** Print a warning when a project manifest is loaded but not
   applied.
3. **Default on, with `--no-manifest-guard`** for scripted lanes that already
   run their own checks.
