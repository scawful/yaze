# Unified ROM Feature Model (retiring "Lyra")

**Status:** PROPOSED. scawful asked for this on 2026-11-28. P0 ships in
v0.9.0. On 2026-11-28 scawful ruled that P1-P3 land in v0.10. Open questions
2 and 3 still need a ruling before P3.
**Owner:** Claude-Release (yaze side). The Oracle Python side stays with
Antigravity (AFS `20261128T154609-2dcde117`).
**Related:** `removed operating-rules.md (git history)` §7 (Zero-Leak Naming
Rule), `docs/internal/plans/next-release-readiness-2026-11-28.md`.

## Problem

"Lyra" is an Oracle-of-Secrets name that leaked into the editor core:

- About 3,100 matches across about 180 files: src/rom (340), src/app/editor/overworld
  (564), src/cli (311), src/core (269), src/zelda3/overworld (246), tests
  (1,350).
- It names three different things:
  1. **The in-ROM special-overworld directory.** `OOSOW192` at PC `0x147000`,
     for maps `$A0-$BF`. Revisions 3/4/5 are native; revisions 1/2 are offline
     A0.
  2. **A sidecar architecture.** It includes the `yaze.lyra-terrain` JSON
     document (project key `lyra_terrain_file`), build-request and
     save-transfer JSON kinds, and the `lyra_private_reservation` manifest key.
  3. **An integrity policy.** Each directory entry has a CRC32 and the
     descriptor has its own CRC. Any mismatch makes the layout `kInvalid`.
- `kInvalid` blocks overworld load (`overworld.cc:198-201`,
  `overworld_editor.cc:965-969`) and every save
  (`Rom::CheckLayoutWritable/Saveable`).
- Only the typed save path reseals the CRCs (`Rom::CommitNativeTerrainImage`).
  An edit made with ZScream, asar or a hex editor therefore locks the
  overworld until someone runs `z3ed lyra-crc-refresh`.

Each yaze-expanded format detects itself in its own way: `OOST`, `OOSX`,
`OOSO`/`OOSD`, `OOSG`, `OOSR`, `WKPM`/`WSR*`. `ProjectCapabilityReport`
(`core/project.h:44-135`) is the closest thing to a registry, but:

- it special-cases Lyra;
- it does not cover `OOST`, `OOSO`/`OOSD` or `OOSR`;
- no load or save gate consults it.

## Target model

There is one `RomFeatureSet`. It is computed once per ROM load and refreshed
after a save. Every editor, gate and `z3ed` command reads it. Each feature has
four parts:

| Field | Meaning |
|---|---|
| `id` | Stable capability name. It describes what the feature does, not which hack uses it. |
| `tier` | `vanilla`, `zscream` or `yaze_expanded` |
| `detector` | How the feature is found in the ROM: version byte, magic or fingerprint |
| `integrity` | `none`, `advisory` (warn on load, recompute on save) or `strict` (refuse writes) |

The tiers:

1. **Vanilla ALTTP.** This is the baseline, so it needs no detector.
2. **ZScream / ZSCustomOverworld.** The version byte is at `0x140145`
   (v1/v2/v3). The ZS/EA tail and the per-sheet layout come from
   `OverworldVersionHelper` and `zscream::DetectLayout`.
3. **yaze-expanded.** Each feature has its own header. Some build on ZScream;
   others stand alone. The table below lists the current formats under their
   proposed names. The on-disk magic stays the same.

| Capability id (proposed) | Builds on | Current magic / name | Integrity |
|---|---|---|---|
| `special_overworld_directory` | ZScream v3 | `OOSOW192` rev 3/4 ("Lyra native") | advisory for data entries, strict for code/binding entries 300/301 |
| `page_tile16` | `special_overworld_directory` | rev 5 ("page-local Tile16") | advisory; experimental flag |
| `per_world_tile16_banks` | ZScream v3 | `OOST` v1 | advisory |
| `expanded_tables` | standalone | `OOSX` v1 | none |
| `expanded_dungeon_objects` / `expanded_dungeon_doors` | standalone | `OOSO` / `OOSD` | none |
| `expanded_rooms` | standalone | `OOSR` v1/v2 | none |
| `graphics_sheet_window` | standalone | `OOSG` | none |
| `compiled_wall_kits` | standalone | `WKPM` / `WSR1` / `WSR2` | none |

The sidecars go away. Authoring data lives in the ROM plus the project
manifest. Offline A0 revisions 1/2 and the `yaze.lyra-terrain` document get a
one-time importer (Phase 3) and are then removed.

## Phases

**P0: CRC warn-and-load (Lyra Option 1). Approved 2026-11-28; in progress.**
- A CRC mismatch on a mutable data entry loads with a warning.
- A typed save recomputes the entry and descriptor CRCs.
- A damaged header, a bad fingerprint, or changed code/binding entries
  (300/301) still refuse to load.
- `z3ed` reports the same warning.
- Target: v0.9.0.

**P1: `RomFeatureSet` registry. Pure addition.**
- Build it from `InspectOverworldLayout`, the `ProjectCapabilityReport`
  detectors, and the OOST/OOSO/OOSD/OOSR readers.
- Route the load and save gates through it.
- Expose it in `z3ed rom-features --format=json` and the project panel.
- Replaces the four dead capability checkboxes found by the release audit
  (`project_management_panel.cc:519-534`).

**P2: Mechanical rename in `src/rom`, `src/zelda3` and `src/core`.**
- `Lyra*` becomes `SpecialOverworld*`, per operating rule §7.
- `lyra_layout_descriptor.{h,cc}` becomes `special_overworld_directory.{h,cc}`.
- `Rom::InspectLyraLayout` becomes `Rom::InspectSpecialOverworldDirectory`.
- CLI keeps deprecated aliases (`lyra-crc-check` → `special-overworld-crc-check`)
  for one release.
- Coordinate with open branches. `codex/stable-beta-yaze` and three others call
  `InspectLyraLayout`; land or rebase them first.

**P3: Retire the sidecars.**
1. Add one importer: `z3ed project-import-special-overworld`. It reads
   `lyra_terrain_file`, applies the data to the ROM through the typed writer,
   and removes the project key.
2. Remove `yaze.lyra-terrain` reading, the build-request and save-transfer
   kinds, offline revisions 1/2 and the private reservation, one release after
   the importer ships.

**P4: Docs.**
- Write a public "ROM feature support" page listing vanilla / ZScream /
  yaze-expanded features and their integrity policy.
- Replace the stale `docs/public/usage/overworld-loading.md` text
  ("native revisions 3/4"; revision 5 also exists).

## Open questions for scawful

1. **Timing. Decided 2026-11-28: P1-P3 land in v0.10.** P0 goes in v0.9.0.
   P2 touches about 180 files that four open branches also edit.
2. **Sidecar retirement.** Is a one-time importer enough, or do the offline
   A0 revisions 1/2 still have users?
3. **On-disk magic.** Keep `OOSOW192` / `OOS*` magic as-is (recommended:
   existing ROMs carry it), or version a neutral magic?

## Coordination

- The AFS claim is `20261128T200647-8113d324`.
- The Oracle Python CRC side belongs to Antigravity.
- Codex is on hold to save quota.
