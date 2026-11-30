# Next Release Readiness Audit (after v0.8.0)

**Date:** 2026-11-28
**Source:** local `master` at `b5eba9e7a` (835 commits ahead of `origin/master` `3c3f90288`)
**Range:** `v0.8.0..b5eba9e7a`: 1300 commits, 157 `feat`, about 1940 files changed
**Method:** four read-only reviewers (overworld, dungeon, graphics/sprite/message,
shell/network/agent) plus direct spot checks. No local build or test run. The CI
results come from the last pushed `master` run.

## Verdict

Not ready to bump. 12 blockers are listed below. 4 are build/CI, 6 are
data-loss or security, and 2 are docs. Most new features are ready or ready as
experimental once these are fixed.

### Status update (2026-11-28, Claude-Release)

| Blocker | State | Where |
|---|---|---|
| Linux / MSan build breaks | Fixed | master `da2aae926` |
| Windows failures, push, CI | Push running; CI not read yet | master |
| `overworld-tile16-swap --write` | Fixed | `444d0097b` |
| Self-update in packages | Compiled out in `release` preset | `ded41276f` |
| HTTP API in packages | OFF in `release` preset | `9d0be3783` |
| Auto-restore ignores setting | Not a bug: `~/.yaze/yaze_settings.ini` is the file both use; covered by `project_workspace_test.cc:544` | — |
| In-place trunc writers | ZSPR/palette/map BIN atomic + `.bak`; BIN in close prompt; Wall-Kit already atomic | `9d61f65d6` |
| Ungated `$F7` decode | Gated on OOSO magic | `1977784c9` |
| Lyra CRC lockout | Warn-and-load, reseal on Save | `9de11f617` |
| Docs | Release notes + changelog drafted | working tree |

Commits without a master SHA are on `claude/release-blockers-20261128`.

## Blockers (fix before the version bump)

### Build and CI

1. **Linux GCC-12 build break.**
   - `src/cli/handlers/game/overworld_tile_reference.cc:24-31` passes a
     `std::string_view` to `absl::StripAsciiWhitespace`, `absl::SimpleHexAtoi`
     and `absl::StrFormat`.
   - The Ubuntu 22.04 abseil (`absl::debian2`) has no overloads for those calls.
   - CI run 44312634661 fails `Build - Ubuntu 22.04` and `Test - Ubuntu 22.04`.
   - The error is still in `HEAD`.
2. **Memory Sanitizer build break.**
   - `test/unit/rom/lyra_layout_descriptor_test.cc:3621` declares
     `for (const auto [capacity, revision] : ...)` and lambdas capture
     `revision` (lines 3765, 3778, 3781).
   - The MSan clang rejects a capture of a structured binding.
   - The error is still in `HEAD`.
3. **Windows unit failures on run 44312634661.** Recheck these after the push:
   - `EditorManagerSpriteLifecycleTest.FailedDescriptorWriteKeepsSavedSpriteBindingPendingUntilRetry`
   - `NativeOverworldProjectImportTest.RejectsConflictingManifestOutput`
   - `NativeOverworldProjectImportTest.SourceRefreshBindsOutputAndGuardsAdapter`
   - `DungeonWorkbenchObjectSizeUiTest.IcePropsOfferOnlyMappedVariants`
   - `ProjectOpenResilienceTest.StaleSpecSha1WithValidSpecAdoptsOnlyThatKeyAndOpens`
     and at least one more `ProjectOpenResilienceTest` case (line 658)
4. **CI has never run on 835 local commits.** Push them, then run the full CI
   and a `Release` dispatch with `publish=false` on the candidate SHA.
   `docs/internal/release-checklist.md` requires both.

### Data loss and security

5. **`z3ed overworld-tile16-swap --write` overwrites the input ROM.**
   - With no `--output`, it saves to `rom->filename()` with
     `settings.backup = false`
     (`overworld_tile16_inventory_commands.cc:617-623`).
   - It has no readback and no `--allow-project-rom` guard.
   - Fix: set `require_backup`, add the Oracle-checkout guard and a reopen check,
     like `overworld_commands.cc:321` and `:1895`.
6. **Local self-update is compiled into macOS release packages.**
   - It turns itself on for any binary under `/Applications/yaze.app`
     (`local_update_channel.cc:152-154`) and polls every 10 s from the frame
     loop (`editor_manager_frame.cc:105`).
   - The update script re-signs the app ad hoc (`yaze-update.sh:212`).
   - Fix: a CMake option, OFF in `release`.
7. **Auto-restore ignores `restore_last_session`.**
   - `src/app/main.cc:582-593` reopens the last project unless
     `YAZE_APP_DATA_DIR` is set or `--startup_welcome=show` is passed.
   - It never reads `UserSettings::restore_last_session`.
8. **`YAZE_ENABLE_HTTP_API` is not pinned in the `release` preset.**
   - `CMakePresets.json:818-826` inherits OFF from the EDITOR profile default.
   - A cached `YAZE_BUILD_PROFILE=FULL` turns it ON.
   - That one option compiles out the gateway, live sync, editor-control RPC,
     and the companion endpoints.
   - Fix: pin `"YAZE_ENABLE_HTTP_API": "OFF"` in the preset.
9. **Two writers overwrite Oracle source-tree files in place**
   (`std::ios::trunc`, no temp file, no backup):
   - ZSPR **Import into Form**: `src/app/editor/graphics/link_sprite_panel.cc:1472`
     (`.bin`) and `:1495` (`.pal`). One click writes, with no confirm.
   - Dungeon-map BIN: `src/zelda3/screen/dungeon_map.cc:442`. BIN edits are not
     in `HasPendingScreenChanges` (`screen_editor.h:99-102`), so closing gives
     no unsaved-changes prompt.
10. **Two dungeon risks.**
    - **Wall-Kit Studio:** saves rewrite `wall_profiles.json` and the wall-words
      file with no conflict check (`dungeon_room_diagnostics.cc:463-469`,
      `:1083-1089`). Fix: route them through `PublishSourceArtifacts` with the
      hash taken at load time, as the Abyss style writer does.
    - **$F7 decode:** `$F7` 5-byte expanded-object records decode on every ROM
      (`room.cc:2563`, `dungeon_stream_allocator.cc:397`). Vanilla has 0 such
      records. A third-party hack that uses object `0xF7` would be read and
      saved wrong. Fix: gate on the OOSO header or manifest.

### Docs

11. **No release notes exist for the new work.**
    - `docs/CHANGELOG.md` and `docs/public/reference/changelog.md` changed by 9
      lines since v0.8.0.
    - `docs/public/release-notes.md` has no next-version section, so
      `scripts/release/extract-release-notes.sh` fails the release job.
12. **Stale release docs.**
    - `docs/public/release-notes.md` still says v0.8.0 is "Release candidate";
      it shipped 2026-11-03.
    - The `docs/CHANGELOG.md` "Unreleased (after v0.8.0-exp.1)" section sits
      under `## 0.8.0`.
    - `CHANGELOG.md:106` says pause-map saves are blocked. Dungeon-map Tile16
      saves are now unblocked behind `kSaveDungeonMaps`.

## Should fix (not blocking; label or fix)

| # | Item | Evidence |
|---|---|---|
| S1 | Four capability-profile checkboxes do nothing ("Expanded Graphics Sheets", "Expanded Entrances", "Expanded Transports", "Compiled Wall-Kit Profiles") | `project_management_panel.cc:519-534`; no reader outside the panel and `project.cc` |
| S2 | Collision Studio **Load Rules** / **Reset Defaults** drop unsaved edits with no confirm | `expanded_area_inspector_panel.cc:515,530` |
| S3 | Font Studio glyph paint, bulk import and Spanish preset have no Undo; a short `font_widths.bin` is applied partially | `message_editor_font.cc:268,317-345,370-374,539` |
| S4 | Sprite **Apply to ROM** (8 property bytes) has no Undo | `sprite_directory_view.cc:1926-1929` |
| S5 | Palette preset `presets.json` / `.pal` are not written atomically | `palette_preset_library.cc:149,417` |
| S6 | macOS launch puts `/opt/homebrew/bin` and `~/.local/bin` **ahead of** the system PATH | `src/app/main.cc:338-348` |
| S7 | A hard-coded personal identifier ships in the URL handler | `mac_document_delegate.mm:55` (`com.scawful.yaze.qualified/proposals`) |
| S8 | `--enable_api` / `--server` with no token binds `0.0.0.0` with no auth and CORS `*`. Dev and nightly builds only; present in v0.8.0 | `http_server.h:168-169`, `http_server.cc:364-366`, `api_handlers.cc:57` |
| S9 | The gRPC test harness binds `0.0.0.0` with insecure credentials when `--server`/`--enable_test_harness` is passed; it is in release builds and present in v0.8.0 | `unified_grpc_server.h:67`, `application.cc:113` |
| S10 | Font default changed from Karla to Inter; users who chose Karla are switched silently | `font_loader.cc:183,188`; release-note item |
| S11 | The custom-object wizard can leave an orphan `.bin` if the project is not saved | `custom_object_create_dialog.cc:192-194` |
| S12 | Relocation was added to `DungeonEditorSystem::SaveDungeon` / `DungeonObjectEditor::SaveRoom`, which have no transaction and no callers | `dungeon_editor_system.cc:76-129` |
| S13 | The Inventory panel recomputes the swap preview every frame (not measured) | `tile16_inventory_panel.cc:769` |
| S14 | Page Tile16 rev 5 calls itself a prototype in source | `lyra_layout_descriptor.h:23`; label it experimental in the notes |

## Feature inventory

Verdicts:
- READY: ship as is.
- EXP: ship, labeled experimental.
- WORK: see the blocker or should-fix item named in the row.
- HOLD: keep out of packages.

"Tests" means the test file exists. No test was run for this audit.

### Overworld / Tile16 / collision

| Feature | Audience | Verdict |
|---|---|---|
| Native special overworld / Lyra tail maps (aux palettes, rev-3 dirs, pointer mirrors, graphics seal, entity limits) | Oracle | EXP |
| Page-local Tile16 rev 5 (`YAZE_EXPERIMENTAL_PAGE_TILE16=1`) | Oracle/dev | EXP (default off) |
| OOST World-1 Tile16 bank switcher + Tile16 Inventory Manager + `tile16-stats`/`tile16-swap` | Oracle; inventory general | WORK (#5) |
| Source-sheet collision attributes | Oracle/ZScream | READY |
| Tile16 reference inspector + panel | General | READY |
| Unified canvas writes (Option C) + world visibility | General | READY |
| Tile16 range copy/paste, classify, clone, unused filter | General | READY |
| Shape Presets | General | READY |
| Tile catalog / tile8 graph / reuse audit CLI | Dev/agent | READY |
| Flight-path & spot editor (65816 simulator) | Oracle-leaning | EXP |
| Bird drop-offs + entrance names overlay | General | READY |
| Oracle tile type names | Oracle | READY |
| OW Collision Studio + editable rules + capability profiles | General | WORK (S1, S2) |
| OW UI polish (annotation toggles, area-graphics tabs, live palette context menus) | General | READY |
| ZScream entrance/exit/header parity | General | READY |

### Dungeon

| Feature | Audience | Verdict |
|---|---|---|
| Guarded CLI writers (chest receipts/table, remove-door, object plans) | General/agent | READY (docs gap) |
| Pot items: append, relocate, pairing, bank operand | General | READY |
| Read-only CLI: object-extents, sprite labels, import refusal detail | Dev/agent | READY |
| Custom object slots (0x32 0B/0C, 0x6E/Handler3) | Oracle | EXP (flag off) |
| New Custom Object wizard + `object_handler.asm` patcher | Oracle | EXP (S11) |
| Stream auto-relocation (copy-on-write) on GUI save | Oracle/expanded | READY (S12) |
| Wall kits: WKPM/WSR1/WSR2, Gallery + try-on, Wall-Kit Studio | Oracle | WORK (#10) |
| Eon Abyss GBC view | Oracle | EXP |
| Named room states / water classes | Oracle | READY |
| IDE explorer, room document tabs, authoring inspector, RoomGraphics | General | READY (needs native check) |
| Minecart split/audit, `dungeon-path-audit` | Oracle | READY |
| OOSO/OOSD expanded objects/doors, `$F7` codec, design-audit | Oracle/expanded | WORK (#10) |

The DA-1 to DA-5 Dungeon completion gates are all still open. The new work
moves DA-1, DA-2 and DA-3, but no commit closes one.

### Graphics / sprite / message / screen

| Feature | Audience | Verdict |
|---|---|---|
| Source-bound sheet layouts and source saves | Oracle | EXP |
| ROM sheet save: Lyra in place, 255-sheet `$23` table, relocation, `graphics-doctor --headroom` | Oracle + manifest hacks | EXP (`kSaveGraphicsSheet` off) |
| Art import: quantizer, stamp slicer, palette presets, 4bpp live edit | General | WORK (S5) |
| Graphics Workbench, drag-drop to Tile16, 4bpp asset browser | General | READY (needs native check) |
| Sprite Directory, notes, ROM properties, OAM/NPC tools, 24h schedule | General/Oracle | WORK (S4) |
| `z3ed sprite-render` | Agent/CLI | READY |
| ZSPR studio, mask/wardrobe library, ZSM canvas | General/Oracle | WORK (#9) |
| Message Writer layout, Preview window, dictionary filter | General | READY |
| Dialogue Review, usage index, shared notes, cross-editor studio | Oracle/project | EXP |
| Message clipboard + New message append to the expanded bank | Expanded-bank hacks | READY |
| Charmap, 2bpp Font Studio, translation workspace | General | WORK (S3) |
| Attract scene document/importer/compiler | Dev (library only) | READY, leave out of notes |
| Dungeon pause-map labels, map BIN I/O, map Tile16 save | Oracle/general | WORK (#9) |

### Shell / network / agent

| Feature | Audience | Verdict |
|---|---|---|
| Gateway / live sync / remote API | Dev/agent | HOLD (compiled out; pin it, #8) |
| Editor-control RPC, Showcase, live companion viewport | Dev/agent | EXP UI / HOLD RPC |
| iOS Companion + `yaze://pair` | Dev | HOLD (not packaged) |
| Local self-update | scawful only | WORK (#6) |
| Auto-restore last project | General | WORK (#7) |
| `yaze-proposal://` URL scheme | Oracle/dev | EXP (S7) |
| Inter / JetBrains Mono default fonts | General | READY (S10 note) |
| UI overhaul, ViewportLayoutState, EditorFrame, popout/dock-back, layout presets, focused views | General | EXP |
| Annotations on rooms/maps/sheets | General/Oracle | EXP |
| 3-tier project profiles | General | EXP (S1) |
| Build identity in the status bar | General | READY |
| AI CLI harness profiles, model discovery | Dev/agent | EXP |
| Review Boards v2, Planning Ops, Agent Desk, proposal-state | Dev/Oracle | EXP |
| Play checkpoints, in-play notes | Oracle | EXP |

## Duplicate commits (history only, code exists once)

- `3a306bd77` = `62027612b` (OOST Tile16 bank)
- `7e8744b8f` = `ab25b7f97`
- `94e30a01a` = `9252689e1` (wall-kit gallery)
- `16dfefeb0` = `397544219` (custom object wizard)
- `08f050aa9` = `75c3004b0` (chest-table writes)
- `cb2e10cf3` = `add4f6e72` (annotations)

List each feature once in the notes.

## Not verified by this audit

- No local build or test run. Test files exist; whether they pass is unknown.
- No native GUI check of the new panels (IDE explorer, Wall-Kit Studio,
  Graphics Workbench, Collision Studio, UI overhaul).
- `031b71262` clears `expected_hash` before the save-time graphics layout check
  when the session baseline matches. Not traced.
- No release preset configure to see the `HTTP API Server: OFF` log line.
- Whether the macOS package bundles `yaze-update`.

## Proposed order

1. Fix blockers 1-2, push `master`, read CI (fixes 3-4).
2. Fix blockers 5-10 (one commit each).
3. Decide the version number and write the notes (11-12).
4. Run `Release` with `publish=false` on the candidate SHA and record it in
   `docs/internal/release-checklist.md`.
5. Bump `VERSION`, tag.
