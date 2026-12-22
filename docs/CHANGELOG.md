# Changelog

High-level release summary. For detailed notes, see
`docs/public/reference/changelog.md`.

## 0.9.1 (in preparation)

Stabilization release line after v0.9.0. See `docs/public/release-notes.md`
(v0.9.1) for scope and verification notes.

- Desktop build and test stabilization across Linux, macOS, and Windows,
  including signed-overflow guards for Tile16 toolbar and sheet grid row
  calculations.
- Content-bound compiled build receipts that reject superseded cartridges and
  cap recorded ROM sizes, plus safer room-state and proposal draft checks.
- `dungeon-place-torch` adds a lightable torch to a room and refuses one past
  the 16 slots torches share with pots, pegs, rocks and blocks.
- Expanded `z3ed` dungeon and overworld authoring support (`dungeon-move-torch`,
  named dungeon objects in `list-objects`/`describe-room`/`room-diff`,
  staircase property aliases, and multi-world graphics source imports).
- CI and release hygiene: explicit skipped reporting when `ORACLE_ROM_URL` is
  unset, and preparation for unpublished v0.9.1 release package dry runs
  without reusing the v0.9.0 tag.

## 0.9.0 (in preparation)

Development line after v0.8.0. See `docs/public/release-notes.md` (v0.9.0)
for highlights and the experimental and package-excluded features.

- Editor shell: shared editor frame, responsive chrome, pop-out/dock-back
  windows, layout presets, focused project views, annotations, project
  capability profiles, build identity in the status bar, and Inter /
  JetBrains Mono as the default UI / code fonts.
- Overworld: unified-canvas cross-world writes and world visibility, Tile16
  range copy/paste, clone, classify and unused filter, Shape Presets, Tile16
  reference inspector, bird drop-off and entrance-name overlays, live
  palette context menus, Collision Studio, and ZScream entrance/exit/header
  parity.
- Dungeon: explorer with room document tabs and authoring inspector, named
  room states, path/minecart/design audits, and (experimental) wall kits,
  Wall-Kit Studio, the New Custom Object wizard and expanded objects/doors.
- Graphics, sprites and messages: Graphics Workbench, 4bpp asset browser,
  quantizer, stamp slicer, palette presets, Sprite Directory, ZSPR studio,
  Writer layout, Message Preview window, Dialogue Review, usage index,
  New message, charmap, Font Studio and translation workspace.
- z3ed: guarded writers and read-only audits listed in the release notes.
- On ROMs without expanded Tile16 storage, the Tile16 selector and editor stop
  at tile `0xEA7`. Save writes only the first 3752 definitions there, so edits
  to `0xEA8`-`0xFFF` (including stamp spill-over) were previously lost on
  save without a message ([#33](https://github.com/scawful/yaze/issues/33)).
- Native special-overworld (OOSOW192) ROMs with stale data or descriptor
  CRCs load with a warning instead of being refused; Save reseals them.
  Code and reader-binding entries (300/301) stay strict.
- Staged OOSR v2 authoring ROMs open in the Dungeon Workbench canvas and
  save rooms `$000`-`$13F` again; only compiled v2 output stays matrix-only.
  Object, door, sprite and entity saves for split rooms `$140`-`$14F` are
  refused with a message until that path is verified.
- Five-byte expanded `$F7` object records decode only on ROMs that carry the
  OOSO table; other ROMs keep vanilla object `$F7`.
- ZSPR "Import into Form", palette files and the dungeon-map GFX BIN are
  replaced atomically with a `.bak` copy. An unsaved map GFX BIN now appears
  in the close prompt.
- `z3ed overworld-tile16-swap --write` keeps a backup, verifies the written
  file and refuses an Oracle project checkout without `--allow-project-rom`.
- Release packages compile out local self-update and the HTTP API.
- Undo and viewer lookups no longer rebind a Dungeon viewer that shows
  another room, which cleared its selection and finished in-progress drags.
- Release packages report the `release` build channel instead of `dev`.

## 0.8.0

- Prepared the unsuffixed desktop release with fixes made after the first
  experimental download. It includes Dungeon Workbench updates, graphics import
  and palette selection, message-editor preview/list improvements, safer file
  operations, portable package fixes and project-integer validation that reports
  malformed settings without crashing. See `docs/public/release-notes.md` for
  the shipped scope and limits.
- Added **List** and **Icons** views to the Workbench object browser. Both views
  share the existing filters, selection and placement actions.
- Made the Workbench's right side focus on navigation: Selection fits its
  content, leaving more space for Room Matrix and the entrance list. The
  navigation sections can collapse, and their split can be resized.
- Kept the remaining Dungeon completion roadmap and Oracle expanded-map
  Build/Test qualification separate from the 0.8.0 package release.

## Included in 0.8.0 (after v0.8.0-exp.1)

These changes landed after the published prerelease and shipped in the
0.8.0 release; they are not part of the v0.8.0-exp.1 downloads. See the
[release/source matrix](internal/status.md#lyra-source-and-qualification-boundaries).

- Lyra gameplay-area documents (schema 5), 192-map navigation, and later
  Tile16 stroke/Undo integration are development work after the schema-3
  prerelease. Full expanded-map Oracle Build/Test is not release-qualified.
- PNG/palette-strip import and the Sheet Browser palette selector are later
  graphics work. The release-hardening patch keeps the existing import window
  and moves its drawing component into the graphics feature-view module.
- Interactive raw-ROM opens share one path. File > Open ROM, Recent Files,
  backup restores, iOS document opens, and the web build's drop zone and
  picker show the ROM load options dialog only when no project is open and
  the ROM has no remembered choice. "Remember for this ROM file" (on by
  default) stores the custom overworld and special world tail (0xA0-0xBF)
  choices for that ROM; a later open applies them and shows a toast with
  "Change…", and the command palette's "ROM Load Options…" reopens the
  dialog. A remembered choice never upgrades the ROM and is dropped when the
  ROM's ZSCustomOverworld version byte changes. `--rom_file` and the gRPC and
  emulator loaders apply a remembered choice but never wait on the dialog.
- The ROM load options dialog no longer shows the "Upgrade ROM to
  ZSCustomOverworld" checkbox, which nothing applied; Upgrade is in the
  Overworld toolbar. A changed overworld load option applies when the ROM is
  reopened.
- Project font, autosave, and backup preferences apply only while the project
  is open: they are never saved to global settings, and closing the last ROM
  restores the global values. Opening a raw ROM no longer turns autosave on
  globally.
- `z3ed rom-write` and `hex-write` reported `bytes_written` without saving the
  ROM. They now preview by default and save only with `--write`, keeping a
  backup and verifying the reloaded file; writes into an Oracle checkout need
  `--allow-project-rom`. `rom-compare` no longer reports `identical` when bytes
  differ outside its checked regions (`unchecked_diff_bytes`; `--all` locates
  them).
- `scripts/dev/local-workflow.sh test` builds the suites behind the CTest
  preset and runs with the configuration and `--no-tests=error`; it previously
  found no tests and passed. `scripts/yaze` finds preset build directories.
- `--export-schemas` now gives every command a JSON Schema `parameters`
  object (flag names, required flags, booleans, and `<a|b>` choices) and a
  `positional_arguments` list, parsed from its usage string.
- Help and status output use color only on a terminal and honor `NO_COLOR`
  and `TERM=dumb`; help captured by the HTTP API or agent tools is plain
  text. `z3ed help <topic>` matches `--help`, and an unknown help topic exits
  1.
- `debug` with no topic no longer reads past its arguments, `rom` subcommand
  errors print once, `--quiet=maybe` is rejected, and the HTTP API server
  stops before the ROM it serves is freed.
- The AI agent's tool schemas now use the flags each command reads.
  Registered tools take their required and boolean flags from the command's
  usage, the fallback `assets/agent/function_schemas.json` keeps only tools
  the agent can dispatch, and the agent's `dungeon-set-room-property` tool
  uses `--property`. A unit test checks registered tools, the prompt
  catalogue, and the fallback list against each command.
- The z3ed HTTP API binds `--http-host` (default `localhost`) instead of
  every interface, and `POST /api/v1/command/execute` returns `403` unless
  z3ed is started with `--http-allow-commands`.

## 0.8.0 (experimental prerelease: v0.8.0-exp.1)
- **Experimental release.** 0.8.0 packages the merged editor work for Linux,
  macOS, and Windows instead of waiting for Dungeon Editor completion, which
  continues as the next Dungeon milestone. The supported / experimental /
  deferred table is in `docs/public/release-notes.md`. Published 2026-10-28 from `cc673c04f5dae90d17bdc25d0923d540522340c0`;
  [release and packages](https://github.com/scawful/yaze/releases/tag/v0.8.0-exp.1),
  [Release run](https://github.com/scawful/yaze/actions/runs/40781419989). Native GUI/package limitations remain explicit.
- Fixed a use-after-free in `ObjectDrawCodeTest` found by the Memory Sanitizer
  job: the test kept a pointer into a temporary `ReadObjectDrawCode` result.
- Dungeon pot-item edits now use the normal sparse save path without loading
  every room. Disabled pot saving reports the existing Save Scope control and
  preserves the edit for retry; untouched room streams remain unchanged.
- Build Project checks live unsaved project/ROM work and the selected source
  before launching. A failed working-directory change no longer runs a build
  command in the wrong folder.
- Fixed white overworld map and overlay textures caused by an incorrect indexed
  bitmap depth. First-load and recreation coverage now checks rendered colors.
- Dungeon-map layout records now join normal Save/Save As with enabled Save
  Dungeon Maps scope, transaction rollback, retained Undo/Redo, protected
  pointer/artwork ranges, and signed basement boss-floor encoding. Floor
  buttons update the full model and restore the visible floor on Undo/Redo.
  Tile16 artwork, title-screen and overworld pause-map saves remain blocked.
- **Upgrading from 0.7.2**: several saves, z3ed commands, Hack Manifest
  sections, project files, menus, and package layouts behave differently. See
  the **Upgrading from 0.7.2** section in `docs/public/reference/changelog.md`
  before upgrading a project or script.
- **Dungeon Rendering Parity**:
  - Corrected draw routines against USDASM for thin floor and wall strips (the
    `_plus3` solid strips and the `_plus12`/`_plus13` rail-wall routines now
    draw from the object's own origin), wall corners, diagonal walls and
    ceilings, stair priority, rails, moving walls, floor-copy objects, and
    explicit door bodies.
  - Matched individual object families against the disassembly, including
    Somaria paths, pushable blocks, torch codecs, hammer pegs, light beams,
    archery curtains, bombable and rupee floors, big key locks, prison cells,
    the Fortune Teller room, Smithy Furnace, Agahnim's altar, and exact 4-word
    bar-corner payloads.
  - Removed the hard-coded `IsAllBgsObjectId` list. BothBG routing now comes
    from draw-routine registry metadata plus explicit routing for stairs and
    fixed facades, and ObjectDrawer's duplicate dimension switch was replaced
    by `DimensionService`.
  - Fixed dungeon graphics Left/Right palette slot mapping, live palette
    refresh, and placement-ghost palettes. Object selector previews now build
    the room palette in the same CGRAM row layout as the room canvas, and room
    sprite previews use the room's palette-set selectors instead of a fixed
    sprite palette table.
- **Dungeon Editor Workflow**:
  - Kept the room canvas vertically stable by removing the selection action
    shelf and recent-room tab strip above it, replaced the Tools inspector's
    icon strip with a grouped tool chooser, and added **Pop out** (or **Show
    window**) so each tool is drawn in only one place at a time.
  - Toolbar actions that do not fit at narrow widths now move into an overflow
    menu (including full Compare controls) instead of disappearing, recent
    rooms moved into a **Recent Rooms** popup, the Object Selector gained a
    stream filter and **More** menu, and the dungeon palette grid adapts to
    16/8/4/2/1 columns.
  - Made issue capture local and opt-in: reports are no longer auto-saved on
    open, copy, screenshot, or close, and only **Save to Issue Log** writes
    one. The report dialog layout is stable, and object traces replay the
    earlier room-stream objects with layout context.
  - Gave the room canvas, room selector and matrix thumbnails, and Dungeon Map
    previews their own composite textures, so they can no longer overwrite
    one another's room image or the palette the issue report samples.
  - Object Selector cards show a draw-routine badge with the routine family
    and base pattern size in the tooltip.
- **Oracle and Custom Dungeon Assets**:
  - Replaced the modal Custom Object Workshop with a non-modal **Custom
    Assets** mode in the object selector covering the 21 fixed Oracle runtime
    slots (`0x31`, `0x32`, and new `0x54` sprite bodies), with **Edit Tile
    Layout** (desktop only), **Place in Room**, and a **Minecart Routes &
    Collision** shortcut on track slots.
  - Removed the track-corner alias that drew wall corners `0x100`-`0x103` with
    object `0x31` track-corner assets when a project mapped those `0x31` corner
    files (for room renders, only when the room also contained a `0x31` object);
    those IDs now stay wall corners unless the project maps the same ID
    directly.
  - Published custom asset and minecart-track sources with path confinement,
    atomic replacement, rollback, and decoded readback; WASM fails closed.
  - **Custom Assets > Reload Assets** (formerly Reload Workshop) now also
    refreshes external Oracle sprite preview art in every room, Workbench, and
    comparison viewer, and stays available when Custom Objects is disabled.
- **Fail-Closed Save Safety**:
  - Checked dungeon palette, Palette Editor, and Object Tile Editor ROM writes
    against the Hack Manifest when a project manifest is loaded, and extended
    `z3ed dungeon-set-room-property --manifest` checks to room headers and
    message-ID bytes.
  - Made z3ed dungeon write commands (`dungeon-place-object`,
    `dungeon-set-room-property`, `dungeon-generate-track-collision`, and the
    custom-collision and water-fill JSON imports) roll back on failure, and
    blocked ROM saves while Screen Editor or graphics sheet edits are pending.
    Dungeon Save and Apply Room are also blocked while minecart drafts are
    unpublished or Object Tile Editor changes are unapplied.
  - Made ROM backup restore stage the backup as unsaved until Save ROM (with a
    **Discard Restored Backup** option), made `Rom::SaveSettings::backup` copy
    the existing destination file, and marked sessions Modified when only project
    settings or project drafts are unsaved.
  - CRLF `project.yaze` files now load their settings, and a lone carriage
    return is refused on load and on save.
- **z3ed CLI**:
  - Added `dungeon-get-palette`, which resolves a US/OOS room to its shared
    dungeon palette and lists every room using it, and
    `dungeon-set-palette-color`, a dry-run-by-default color edit with
    expected-value checks, manifest ownership, a required backup, atomic save,
    and reopen readback. `palette-set-color --write` now refuses to write;
    previews still work.
  - Added `dungeon-set-door-type`, `dungeon-set-pot-item`, and
    `dungeon-list-pot-items`; added `--include-objects` to
    `dungeon-describe-room` and spawn-point schema output to `--spawn`; and
    made `dungeon-export-custom-collision-json` and
    `dungeon-export-water-fill-json` refuse `--out`/`--report` paths that
    resolve to the ROM.
  - Added `dungeon-remove-object` with exact index, ID, position, size, and
    layer guards, and made `project-bundle-verify --check-rom-hash` accept the
    iOS `romChecksum` manifest field.
- **Appearance and Editor Shell**:
  - Added five editor themes (Blood Moon, Catppuccin Mocha, Dracula, Rosé Pine,
    Temple of Time), with upstream MIT notices for Catppuccin, Dracula, and Rosé
    Pine kept in `assets/themes/THIRD_PARTY_NOTICES.md`; the macOS app bundle
    includes only themes listed in `assets/themes/distributable-themes.txt`.
  - Theme files now get smart defaults for borders, scrollbars, table colors,
    links, and modal backgrounds they leave out (0.7.2 left them opaque black),
    while colors a `.theme` file declares are never replaced.
  - Reworked the welcome screen into a compact start card that never scrolls,
    replaced the Release History card with a Release notes link, and made
    recent-file cards openable from the keyboard.
  - Repaired the editor chooser dashboard: `--startup_dashboard=hide`, light-theme
    card contrast, Display Density, the advertised shortcut, and recent-editor
    parsing. The Performance Dashboard also no longer renders twice per frame.
  - Renamed Tools > Window Finder to **Find Window…** (Ctrl+P), made Help →
    **Keyboard Shortcuts** open the shortcuts browser (Ctrl+Shift+/) instead of
    Settings, and removed the Dungeon Workbench's conflicting Ctrl+Shift+W
    toggle and hint (the chord now only closes the session).
  - Added a drawer icon strip below the right sidebar drawer header, and context
    badges in the header.
  - Showed the hovered overworld map in the status bar and made the Tile16
    selector report its real preferred width.
- **Emulator, iOS, and Platform**:
  - Added TCP endpoint support to the Mesen socket client alongside Unix
    sockets.
  - Fixed the iOS device build and added the remote desktop connection, room
    viewer, command runner, and annotation review views to the iOS app
    target.
  - Routed the macOS Quit menu item through ordered application shutdown.
  - Read Mesen2-OOS CPU registers from the server's lowercase JSON keys; 0.7.2
    read every register as `0`.
  - Paused hidden emulator panels unless **Keep Emulator Running in Background**
    is enabled, and let a saved `Emulator` category be restored at startup.
- **Release Engineering**:
  - Hardened the shared native test step used by CI and release builds: it
    runs against the configured build type (Release for release builds) and
    fails on zero discovered tests, missing or unbuilt test suites, or missing
    or empty JUnit output.
  - Consolidated pull-request WASM validation into one bounded build and
    browser smoke gate.
  - Moved Linux DEB/TGZ packages to an FHS layout and strengthened release
    validation: manifest version and Git SHA must match the release, Linux
    shared libraries resolve and the DEB installs and purges cleanly, the
    macOS app still verifies after relocation with matching bundled assets,
    Windows packaging requires app-local MSVC runtimes, and the NSIS installer
    passes a silent install/uninstall check.
  - `scripts/install-nightly-local.sh` now validates a nightly before switching
    `current` to it. Separately, CMake build presets that used 8 jobs and the
    local build scripts now default to four build workers.
- **Documentation**:
  - Replaced stale feature percentages with an evidence-based tester-readiness
    matrix and a cross-platform artifact acceptance contract.
  - Generated the ALTTP quick reference from pinned usdasm and jpdasm sources,
    added a SNES hardware reference whose register addresses are checked
    against usdasm, and added a check that fails on stale or mismatched
    tables.

## 0.7.2 (July 17, 2026)
- **Dungeon RC Stabilization**:
  - Persisted the latest dungeon save-domain follow-through for entrances and special objects.
  - Rendered dungeon object/sprite selector previews by default and kept workbench-local tools open for mixed Workbench/Window workflows.
  - Hardened ALTTP door placement against invalid non-table positions and pinned the USDASM 12-entry door-table contract in tests.
  - Canonicalized dungeon room-object labels through `room_object.h` and exported those labels through `Zelda3Labels` resource maps.
  - Preserved zero-tile `DrawNothing` logic objects as explicit no-payload cases instead of forcing the conservative 8-tile fallback.
  - Added editable pit-damage room membership controls and hardened the
    pushable-block loader against invalid pointer operands and capacity
    overrun boundaries.
  - Added ROM-backed regression coverage for pit-damage persistence,
    pushable-block capacity, and BG1/BG2 object-overlap ordering.
- **Overworld Follow-through**:
  - Added a canvas context-menu Tile16 sampling action for the right-click eyedropper workflow.
- **Save Safety and Project Reliability**:
  - Made coordinated editor saves whole-ROM transactional so validation,
    backup, or disk-write failures restore the ROM and leave edits retryable.
  - Preserved Save As targets across confirmation prompts and made unsupported
    dungeon stream growth fail closed instead of risking partial writes.
  - Hardened project paths, manifests, hashes, expanded messages, palettes, and
    custom-overworld save boundaries with focused regression coverage.
- **Localization and Platform Reliability**:
  - Added the internationalization catalog pipeline and French localization.
  - Hardened file-dialog initialization plus session, asset, configuration,
    and CLI failure paths across supported desktop platforms.
- **Build/CI and Release Follow-through**:
  - Kept the post-0.7.1 preset build layout and release metadata aligned for
    the 0.7.2 release.
  - Continued WASM/browser, CLI wrapper, sanitizer, fork-PR, and Windows test
    hardening from the post-tag cleanup train.

## 0.7.1 (April 2026)
- **Welcome Screen & Project Startup**:
  - Added a guided New Project flow, async ROM metadata scanning, and recent-project pin/rename/notes actions.
  - Surfaced welcome/startup actions through the command palette and added undo for recent-project removal.
- **Dungeon Editor Parity & Polish**:
  - Restored BG1/BG2 layout routing parity, preserved pit masks, and accepted single-tile `0x034` payloads.
  - Added ROM-backed parity tests/snapshots, replay-geometry selection bounds, and simplified workbench inspector/navigation flows.
- **Editor Memory & Startup Footprint**:
  - Added lazy session-editor construction, deferred hidden full-mode asset loads, overworld eager bitmap trimming, and room-buffer texture release.
  - Split render-target texture creation to keep backend behavior cleaner across platforms.
- **CLI / CI Hardening**:
  - Fixed the WASM dungeon tile-row build path, validated overworld map IDs before ROM access, and hardened Linux GUI smoke-path handling.
- **Deferred to 0.8.0**:
  - z3dk integration planning now covers embedded assembly/lint/LSP workflows, shared Mesen2 plumbing, and `.mlb` export.

## 0.7.0 (March 2026)
- **iOS Remote Control & Review**:
  - Bonjour discovery (`_yaze._tcp.`) auto-finds desktop instances on LAN.
  - Remote Room Viewer: browse and render all 296 dungeon rooms with overlay toggles and metadata.
  - Remote Command Runner: execute z3ed CLI commands from iPad with autocomplete and `--write` safety.
  - Annotation Review Mode: browse, create, edit, and delete room annotations with REST-based desktop sync.
  - Desktop Connection view with discovered hosts list, manual IP entry, and connection status pill.
- **Desktop HTTP API Expansion**:
  - Added command execution endpoint (`POST /api/v1/command/execute`) with CommandRegistry integration.
  - Added command catalog endpoint (`GET /api/v1/command/list`) exposing registered z3ed commands.
  - Added annotation CRUD endpoints (`GET/POST/PUT/DELETE /api/v1/annotations`).
  - Added macOS Bonjour service advertisement (`BonjourPublisher`) for desktop discovery.
- **Editor Completion & Workflow Polish**:
  - Sprite Editor undo/redo landed with snapshot-based actions and unit coverage.
  - Screen Editor undo/redo landed for dungeon map edits; toolbar wiring is re-enabled.
  - Message Editor replace/replace-all is now functional.
  - Music tracker stubs completed (Space rest/key-off, range delete, song rename popup).
- **Dungeon Editor Improvements**:
  - Added `DungeonUsageTracker` visual grids for blockset/spriteset/palette usage analysis.
  - Polished workbench/panel flow with clearer workflow status and return affordances.
  - Extended undo/redo coverage into adjacent dungeon map editing flows (screen editor integration).
- **Custom ROM Hack Features**:
  - Added desktop BPS patch export/import with CRC validation for distributable patch workflows.
  - Strengthened overworld hack editing safety via hard-delete semantics, list/filter/sort + duplicate/nudge iteration flow, and undo-backed batch workflows.
- **CLI Expansion**:
  - Added palette command set: `palette-get-colors`, `palette-set-color`, and `palette-analyze`.
- **Themed Widget System**:
  - Added `BeginThemedTabBar`/`EndThemedTabBar` for consistent styled tab bars across editors.
  - Adopted themed widget APIs in dungeon workbench, status bar, pixel editor, and screen editor.
- **Known deferred items (targeting 0.8.0)**:
  - Persistent overworld scratch pad.
  - Overworld eyedropper tool.
  - Graphics editor clipboard flow.
  - Music SPC/MML import workflow.
  - Final dungeon draw-routine registry dedupe/documentation cleanup.

## 0.6.2 (February 2026)
- **Release & Version Consistency**:
  - Synchronized version artifacts and app-facing release metadata to `0.6.2`.
  - Updated documentation current-release markers and coverage report headers.
- **Oracle Workflow & Validation**:
  - Continued hardening for Oracle smoke/preflight workflows and structural gating.
- **Project Bundle Reliability (`.yazeproj`)**:
  - Improved bundle unpack safety/cleanup behavior and dry-run validation flow.
  - Expanded bundle verify coverage with hash and manifest compatibility checks.
- **Editor UX Polish**:
  - Refined dungeon placement feedback and tile selector interaction ergonomics.

## 0.6.1 (February 2026)
- **Oracle Workflow & Validation**:
  - Added Oracle smoke/preflight command flows in `z3ed` and editor integration for faster structural checks.
  - Added D6 minecart threshold gating (`--min-d6-track-rooms`) to catch track-object regressions.
- **Project Bundle Reliability (`.yazeproj`)**:
  - Added bundle verify/pack/unpack command paths with structured JSON output.
  - Added safer unpack behavior: traversal rejection, failure cleanup by default, and `--keep-partial-output` opt-out.
  - Added `--dry-run` unpack validation and `--check-rom-hash` verification support.
- **Cross-Platform Hashing**:
  - Replaced platform-conditional hash behavior with portable SHA1 output for bundle verification consistency.
- **Dungeon/Overworld UX Improvements**:
  - Added live room limit indicators and improved placement feedback for objects/sprites/doors.
  - Added custom-object overlay visibility controls and D6 quick navigation in workbench.
  - Improved Tile16 selector usability with hover previews, ID jump/filter bar, range validation feedback, and explicit decimal input (`d:<id>`).

## 0.6.0 (February 2026)
- **GUI & Theming Modernization**:
  - Unified themed widget system (`ThemedButton`, `ThemedIconButton`, `SectionHeader`).
  - Standardized semantic color system for all editors (Dungeon, Overworld, Sprite, Graphics).
  - Smooth cross-category editor transitions with global fade effects.
  - Enhanced selection feedback with pulsing borders and animated corner handles.
  - Interactive hover previews in object and sprite selectors.
  - Theme-aware canvas background patterns and adaptive grid rendering.
  - Named workspace presets: Dungeon Master, Overworld Artist, Logic Debugger, Audio Engineer.
- Unified UndoManager with per-editor undo/redo (overworld, dungeon, graphics, music, message).
- SNES priority compositing in dungeon renderer with coverage masks.
- **Dungeon Object Drawing Parity**:
  - 100% vanilla object routine coverage (448/448 objects mapped across all 3 subtypes).
  - Expanded room effects: Moving_Water, Moving_Floor, Torch_Show_Floor, Red_Flashes, Ganon_Room.
  - SNES color math translucent blending for BG2 compositing (`(bg1 + bg2) / 2` with palette-aware nearest-color lookup).
  - 19 parity validation tests covering routine coverage, palette offsets, pit/mask objects, BothBG flags, water objects, room effects, and layer merging.
- Custom collision editor with JSON import/export.
- Water fill zone authoring with brush support.
- Entity drag-drop and selection inspector in dungeon editor.
- Object Tile Editor: visual 8x8 tile composition editor for dungeon objects with trace-based capture, source sheet atlas, per-tile property editing, and write-back to ROM and custom `.bin` files.
- Semantic color system replacing hardcoded ImGui style pushes.
- EventBus migration replacing legacy callback navigation patterns.
- ROM write fences and backup safety infrastructure.
- Viewport-relative sizing helpers for responsive dialogs.
- Dead code cleanup: SessionObserver, PanelManager callbacks, deprecated navigation APIs.

## 0.5.6 (February 5, 2026)
- Dungeon editor minecart overlays: collision tiles, track directions, sprite/stop validation.
- Minecart Track Editor audit: 32 slots, filler detection, missing-start warnings.
- Custom object preview/selection stability and layer-filter-respecting hover.
- Headless ImGui init hardening for editor tests.

## 0.5.5 (January 28, 2026)
- EditorManager refactored for better testability and architecture.
- New test suites: `EditorManagerTest` and `AsarCompilerTest`.
- Robust graphics sheet loading with grayscale fallback.
- Build system improvements: `yaze_core_lib` added, main entry point cleaned up.

## 0.5.4 (January 25, 2026)
- Mesen2 debug panel + CLI tools and bridge updates.
- HTTP API CORS + error handling, model registry caching with refresh support.
- CLI ROM/debug subcommands with sandbox mode for safe ROM edits.
- gRPC stability: SNES Read/Write, auto-init for SaveState/LoadState, Null audio fallback.
- Build/packaging: public headers moved to `inc/`, ccache setup in agent scripts.
