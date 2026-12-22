# Z3ED Command Reference

Complete command reference for the z3ed CLI tool, including all automation and AI-powered features.

## Table of Contents

1. [ROM Operations](#rom-operations)
2. [Editing Commands](#editing-commands)
3. [Testing Commands](#testing-commands)
4. [Resource & Search Commands](#resource--search-commands)
5. [Interactive TUI](#interactive-tui)
6. [Agent CLI](#agent-cli)
7. [Mesen2 Live Debugging](#mesen2-live-debugging)

## ROM Operations

### `z3ed rom read`
Read bytes from ROM at specified address.

**Syntax:**
```bash
z3ed rom read --address <hex> [--length <bytes>] [--data-format <hex|ascii|both>] [--format json|text]
```

**Notes:**
- `--data-format` controls the hex/ascii view of bytes.
- `--format` controls the output structure (json/text).

**Examples:**
```bash
# Read 16 bytes from address 0x1000
z3ed rom read --address 0x1000 --length 16

# Read 256 bytes and display as ASCII
z3ed rom read --address 0x20000 --length 256 --data-format ascii

# Read single byte
z3ed rom read --address 0xFFFF
```

**Output:**
```json
{
  "address": "0x001000",
  "data": "A9 00 85 2C A9 01 85 2D A9 02 85 2E A9 03 85 2F",
  "ascii": ".........,......",
  "length": 16,
  "format": "both"
}
```

### `z3ed rom write`
Write bytes to ROM at specified address.

**Syntax:**
```bash
z3ed rom write --address <hex> --data <hex_string> [--sandbox]
```

**Notes:**
- `--sandbox` writes to a sandbox copy instead of the original ROM.

**Examples:**
```bash
# Write 4 bytes
z3ed rom write --address 0x1000 --data "A9 00 85 2C"

# Write to a sandboxed ROM copy (safe default for edits)
z3ed rom write --address 0x2000 --data "FF FE FD FC" --sandbox
```

### `z3ed rom info`
Show basic ROM metadata.

**Syntax:**
```bash
z3ed rom info --rom <file>
```

**Examples:**
```bash
z3ed rom info --rom zelda3.sfc
```

**Copier headers:** z3ed and yaze strip a 512-byte copier (SMC/SWC) header
when the file size is a 32 KB multiple plus `0x200`, or when the size is
nonstandard and the SNES internal header is valid only `0x200` bytes into the
file (for example `LYRA-v038b.smc`, `0x10083B` bytes). A file whose internal
header is valid in place is never stripped. `rom info` reports
`copier_header`, `copier_header_size`, `copier_header_detection`
(`size_alignment`, `internal_header_offset`, or `none`) and `file_size`;
`size`/`size_bytes` and all ROM offsets exclude the header. Every save writes
the header back in front of the data, so an in-place save (or Save As) keeps
the file's layout, and saving an unedited ROM reproduces the file byte for
byte.

### `z3ed rom diff`
Compare two ROM files.

**Syntax:**
```bash
z3ed rom diff --rom_a <file> --rom_b <file>
```

**Examples:**
```bash
z3ed rom diff --rom_a base.sfc --rom_b mod.sfc
```

### `z3ed rom compare`
Compare a ROM against a baseline to identify differences.

**Syntax:**
```bash
z3ed rom compare --rom <file> --baseline <file>
```

**Examples:**
```bash
z3ed rom compare --rom mod.sfc --baseline vanilla.sfc
```

### `z3ed rom validate`
Validate ROM integrity and structure.

**Syntax:**
```bash
z3ed rom validate
```

**Examples:**
```bash
# Full validation
z3ed rom validate
```

**Output:**
```json
{
  "validation_passed": true,
  "results": "checksum: PASSED; header: PASSED"
}
```

### `z3ed rom generate-golden`
Generate a golden ROM file for testing.

**Syntax:**
```bash
z3ed rom-generate-golden --rom_file <file> --golden_file <file>
```

**Examples:**
```bash
z3ed rom-generate-golden --rom_file zelda3.sfc --golden_file golden.sfc
```

## Editing Commands

These commands operate directly on ROM data (no GUI required).

### Read-only scene review

The four commands below share their analysis with the native editors. Use
matching ROM and project files. Give each PNG a new filename. The commands
never save project edits. The coordinates below are examples from Oracle.

#### Player overlap

In Overworld, enable **Player overlap**, hover and click to pin a silhouette.
Shift-click to set or clear a manual interaction reference. In the CLI, give
the foot center in parent-area **pixels** and the anchor in **Tile16 units**.

```sh
z3ed overworld-overlap --rom="$ROM" --project-context="$PROJECT" \
  --map=0x33 --x=632 --y=606 --form=link --anchor-x=40 --anchor-y=39 \
  --out=palm.png --scale=3 --format=json
```

The left panel shows the visible silhouette in cyan. On the right, orange
marks covered pixels, green and red mark open and blocked feet, white marks
unknown ground, and yellow locates the manual anchor. Repeat with
`--form=minish`. A covered body over an open tile can occur with blocked
feet. Inspect the per-character counts, page, palette, priority, tile type and
graphics source together. An opaque backdrop-color match cannot identify sand.
The anchor is a distance probe. Check movement, harvest and return in play.
Page counts exclude other users. Use `overworld-tile16-refs` and
`gfx-sheet-inventory` before changing shared art.

#### Dungeon action review

In Dungeon → Wall-Kit & Room Studio → Joint inspector → **Review player
action**, use the selected tile or enter coordinates. **Capture before**
retains a session-only baseline. **Inspect now** compares the current room.
Keep the room, layer, entrance and sample coordinates fixed for a comparison.
Each point is the upper left of a 2×2 sample in decimal Tile8 coordinates.

```sh
z3ed dungeon-action-review --rom="$ROM" --project-context="$PROJECT" \
  --room=0xCE --graphics-entrance=0x34 --layer=upper \
  --approach=34,40 --cue=34,38 --contact=32,35 --wrong-try=30,35 \
  --recovery=35,40 --return=32,39 --protect=48,24 \
  --action="Read the rail and reach the chest" --cost="Return along the platform" \
  --baseline="$OLD_ROM" --baseline-project="$OLD_PROJECT" --format=json
```

Inspect object and door ownership, BG1/BG2 words, both collision planes and
any drawing fallback at each point. A `tile_palette_only` result means the
only sampled differences are palette bits 10–12 of the BG words. Inspect
`bg1_palette` and `bg2_palette` separately from the room palette ID.
For each paired stage, `differences` distinguishes collision on each plane,
BG words, graphics bindings and ownership. An editable profile and its
compiled kit can use different source sheets while drawing the same words.
The two baseline flags are optional as
a pair. A baseline ROM can also be used on its own. A compiled candidate needs
its matching authoring project and `--compiled-build-receipt`. A recording path
and declared ROM hash identify a reference only. Confirm continuous access,
the consequence of a wrong turn and the return trip with controller input.

#### Sprite frame ownership

Open Sprite Editor → Spriteset preview → **Frame ownership**. The report
distinguishes the room header, effective graphics set, loaded sheets,
requirements and other actors sharing those slots.

```sh
z3ed sprite-frame-ownership --rom="$COMPILED_ROM" --room=0x00C --id=0x5C \
  --requirements="$REQUIREMENTS" --png=spark.png --format=json
```

Compare `raw_page1` to `page1` before changing a shared sheet. With Oracle
requirements loaded, the Fortress and Coastal Grotto bindings follow both
compiled cache loaders. A matching Spark draw also moves the automatic pose
from $128 to $1A8. Unknown routines and editable inputs retain raw bindings.
Explicit poses and supplied OAM always keep their original tile numbers.

For a room reached from either world, set **World of entry** in the Sprite
Editor or pass the saved world byte to the same check in `z3ed`.

```sh
z3ed sprite-frame-ownership --rom="$COMPILED_ROM" --room=0x07C --id=0x1D \
  --requirements="$REQUIREMENTS" --saved-world=0x40 --format=json
```

The command takes hexadecimal `0x00` or `0x40`. A frame can instead supply
the integer field `"saved_world": 0` or `"saved_world": 64`. If both sources
are present they must agree. An unknown world leaves the base sheets visible.
When `world_dependent_load` is true, repeat the check with the actual entry
world before deciding whether to change the room. A room ID alone never
selects the alternate sheets.

On a verified Fortress cartridge, `fortress_pair_slot` identifies a direct
upload containing Goriya and knight tiles. That slot has no global sheet ID,
so `page1` lists zero there. The hub uses slot 3, leaving its statue and
lizard intact. Both wings use slot 2, leaving their switches in slot 3.
The ghost uses a separate direct upload to slot 0. Each cell lists its
actual source and donor tile when known. A misplaced knight can read Goriya
art even with the correct slot selected.

`compiled_knight_tiles` lists the eight facing and animation entries. The
automatic comparison shows each distinct 16×16 tile once. The PNG's first
column decodes the actual compressed graphics. A reference column appears
only for a known matching donor. A supplied frame reports the original OAM
cells. Runtime uploads still require observed writer evidence.

Read `cell_status` alongside `load_status`. A loaded sheet can satisfy the
room while an observed pose reads the wrong cells. The cell result is
`conflict` when any expected cell disagrees with the load or its recorded
writer, `unknown` when none are comparable, `partial` for incomplete coverage
and `match` for a complete comparison. The separate `conflicting_cells` and
`conflicting_writer_cells` counts can refer to the same cells. A static
match does not certify a later upload or a palette.

Use `--tile=0x128 --large` for an explicit 16×16 pose. The optional grayscale
PNG compares static ROM graphics with expected sheets. It excludes project
overlays and subsequent DMA. For supplied screen positions and writers, omit
`--png` and pass `--frame=frame.json`. The input uses integer fields. Example
structure with synthetic values follows.

```json
{"room":12,"id":92,"frame":120,"oam":[{"index":4,"x_low":254,"y":72,"tile":40,"attr":37,"ext":3}],"writers":[{"tile":296,"source":"test capture","actor":205,"sheet":176}]}
```

Include `rom_sha1` to check the supplied hash against the ROM. Omit writers
without trace evidence. A room-load conflict alone cannot identify the writer.

#### Change a dungeon sprite subtype

`dungeon-move-sprite` accepts an optional `--subtype` from 0 to 31.
Supply the existing coordinates to change just the subtype. Omitting
`--subtype` keeps the previous value. The placement retains its list
index, layer and key drop. The command checks the packed stream before
saving. Use the project's manifest and review the dry run first.

```sh
z3ed dungeon-move-sprite --rom=copy.sfc --room=0x2A --index=2 \
  --x=24 --y=15 --subtype=4 --manifest=hack_manifest.json --format=json
```

The subtype's meaning depends on the game's sprite code. On a disposable
copy, repeat with `--write` and check the complete sprite list using
`dungeon-describe-room`. Compare with the baseline using `dungeon-room-diff`.

#### Recorded gameplay checks

Open **Sprite Editor → Vanilla Sprites → Tile Selector → Spriteset preview →
Gameplay checks**. Choose a local suite and click **Run checks**. The CLI
uses the same reader. Supply either the project directory, `project.yaze`,
or an explicit JSON suite.

```sh
z3ed playtest-regression --suite="$PROJECT" --format=text
z3ed playtest-regression --suite=checks.json --format=json > result.json
```

Check the actor from offscreen load through arrival and return, check a
particular pose, or compare two runs with identical inputs. The first changed
actor, visible frame and loss of health can occur at different times. In the
editor select **Actor**, **Pixels** or **HP** to compare the same frame in both
runs. See [recording formats and a sample suite](gameplay-checks.md).

#### Catalog placement

Use Graphics → Art Catalog → **Placement and tile reuse** to preview a crop
against the selected sheet. **Compare positions** evaluates all aligned
locations. **Apply literal crop** is an explicit undoable editor action.
Inspect shared sheet users and authoring restrictions first. The CLI previews
the same indexed destination without changing it.

```sh
z3ed gfx-catalog-place --rom="$ROM" --project-context="$PROJECT" \
  --catalog="$CATALOG" --asset=minish.bright-pillar --crop=0,0,16,32 \
  --sheet=0x0B --first=best --palette=room-bg:0xBC:3 --png=pillar.png --format=json
```

Take the exact ID from `gfx-catalog-search`. Use a crop aligned to 8 pixels
within the assembled source. The sheet is 128×32. Choose a Tile8 start from
0 to 63 or `best` to minimize occupied changes, then total changed tiles, new
patterns, changed pixels and index. This ranking cannot approve allocation.
The PNG shows before, after and changed pixels from top to bottom. The default
scale is 6. Use `--palette=room-slot:<room>:<slot>:<row>` to require a matching
slot. A palette preview alone cannot establish that the room loads that sheet.

Indexed 3bpp art retains its indices. MCGFX RGBA art uses quantized indices.
For portable inventory paths, set `OOS_REFERENCE_LIBRARY` to an absolute
library root or use the default `~/Zelda/ReferenceLibrary`. Missing images
remain searchable but cannot be placed. No implicit 4bpp reduction occurs.
Each distinct 3bpp character costs 24 bytes before compression. Flip reuse
requires separate tilemap references. Compare ROM storage, VRAM and transfer
costs independently. The example is a diagnostic on an occupied sheet.

### Dungeon Commands

Sprite names: with `--project-context <project.yaze>`, `dungeon-list-sprites`,
`dungeon-describe-room`, `overworld-list-sprites`, `sprite-list` and
`sprite-properties` print the project's name for a reused sprite slot.
Project names come from `[labels_sprite]` in the project file or, for Oracle
of Secrets, `Docs/Dev/Planning/oracle_resource_labels.json`. JSON rows carry
`name`, `name_source` (`project` or `vanilla`) and, for renamed slots,
`vanilla_name`; `sprite-list` prints `0x52: Collectible (vanilla: ZoraKing)`.

Object names: `dungeon-list-objects` gives every object `name` and
`name_source` (`vanilla`, `custom` or `unknown`) next to the existing `id`,
`id_hex` and position fields, in JSON and text. `0x121` is `Barrel`, `0x12D`
is `Interroom stairs (up)`. An id without a catalog entry prints
`Unknown 0x###` with `unknown`; never infer an object's identity from its
rendered colour. Expanded `$F7` records use the expanded catalog's display
name (`custom`); torches and push blocks print `Lightable torch` and
`Pushable block`. `dungeon-room-diff --format json` adds the same `name` and
`name_source` to added, removed, moved and resized objects. Its text sentences
are unchanged. `dungeon-describe-room --include-objects` keeps its existing
`name_source` values (`vanilla_object_catalog`, `oracle_*_keyblock`) and adds
`expanded_object_catalog` and `project_object_labels`.

A hack can rename vanilla ids it repurposes with an object label table, for
example Oracle draws every underworld `0x11C` (vanilla `Large brazier`) as a
Minish pot:

```json
{"schema_version": 1,
 "objects": [{"id": "0x11C", "name": "Minish pot",
              "source": "Masks/minish_portal_engine.asm:7"}]}
```

Pass it with `--object-labels <path>`, or keep it at
`Data/dungeons/object_labels.json`. Without the flag the three commands use
the first table found next to the manifest's expanded object catalog, under
the project's code folder, or in `Data/dungeons/` beside `--manifest` (or the
project's manifest) or its two parents. A renamed entry prints the project
name as `name` (`custom`, or `project_object_labels` in describe-room) and
the catalog name as `vanilla_name`; `dungeon-list-objects` also prints the
table path as `object_labels`. A malformed table or a missing
`--object-labels` file is an error.

- `dungeon-describe-room --room <hex> [--include-objects] [--object-labels <path>]`
- `dungeon-list-sprites --room <hex>`
- `dungeon-list-objects --room <hex> [--manifest <path>] [--object-labels <path>]`
- `dungeon-list-custom-collision --room <hex> [--tiles <hex,hex,...>] [--nonzero] [--all]`
- `dungeon-export-custom-collision-json --out <path> [--room <hex> | --rooms <hex,hex,...> | --all] [--report <path>] [--sandbox]`
- `dungeon-import-custom-collision-json --in <path> [--dry-run [--report <path>]] [--sandbox | --mock-rom] [--replace-all --force]`
- `dungeon-export-water-fill-json --out <path> [--room <hex> | --rooms <hex,hex,...> | --all] [--report <path>] [--sandbox]`
- `dungeon-import-water-fill-json --in <path> [--dry-run [--report <path>]] [--sandbox | --mock-rom] [--strict-masks]`
- `dungeon-minecart-audit [--room <hex> | --rooms <hex,hex,...> | --all] [--only-issues]`
- `dungeon-map --room <hex> [--layer <0|1|2>]` *(overlays Oracle custom collision tiles when present)*
- `dungeon-list-chests --room <hex>`
- `dungeon-set-chest-item --room <hex> --index <int> --item <hex> [--expect-item <hex>] [--write]`
- `dungeon-prune-chest-rows (--room <hex> | --all) [--write]`
- `dungeon-get-entrance --entrance <hex> [--spawn]`
- `entrance-info --entrance <hex> [--spawn]`
- `dungeon-export-room --room <hex> [--objects-out <new.bin>] --format=json`
- `dungeon-place-sprite --room <hex> --id <hex> --x <int> --y <int> [--subtype <int>] [--layer <0|1>] [--manifest <path>] [--write]`
- `dungeon-place-object --room <hex> --id <hex> --x <int> --y <int> [--size <int>] [--layer <0|1|2>] [--manifest <path>] [--write]`
- `dungeon-remove-object --room <hex> --index <int> --expect-id <hex> --expect-x <int> --expect-y <int> --expect-size <int> --expect-layer <0|1|2> [--manifest <path>] [--write]`
- `dungeon-place-torch --room <hex> --x <0..62> --y <0..62> [--layer <0|1>] [--lit] [--write]`
- `dungeon-move-torch --room <hex> --from-x <int> --from-y <int> --to-x <int> --to-y <int> [--layer <0|1>] [--write]`
- `dungeon-set-door-type --room <hex> --x <int> --y <int> --type <hex> --expect-type <hex> --manifest <path> [--write]`
- `dungeon-write-compiled-room-doors --room <hex> --room-doors-json <path> --manifest <path> [--doors-json <path>] [--write]` — replace a room's door list from JSON (`[{dir,pos,type},…]` or `{"doors":[…]}`); OOSD-aware; dry-run by default with readback on `--write`
- `dungeon-list-pot-items --room <hex> [--pair-liftables]`
- `dungeon-set-pot-item --room <hex> --index <int> --expect-position <hex> --expect-item <hex> --item <hex> --manifest <path> [--write]`
- `dungeon-get-room-tiles --room <hex>` *(stubbed)*
- `dungeon-tile8-catalog [--room <hex> [--character <000..1FF>]] [--sheet <hex>] [--tile <00..3F> | --tiles <hex,...>] [--rooms <hex ranges>] [--world <0..3>] [--budget <class>] [--strict]`
- `dungeon-tile-types --room <hex> [--layer upper|lower|both] [--type <hex>] [--no-rows]`
- `dungeon-set-room-property --room <hex> --property <name> --value <value> [--manifest <path>]`
- `dungeon-room-states --room <hex> [--room-states <manifest.json>] [--state-root <dir>]`

Use `dungeon-tile8-catalog --room=099 --character=1EC --format=text` to see
which physical sheet supplies Link's lamp graphics and which owners in the
traced dungeon rooms still use those pixels. IDs and ranges are hexadecimal.
`--room` selects the room whose sheets you want to inspect. Add
`--rooms=097-099` to narrow the reference scan itself. Use
`--budget=discretionary_retirement_review` to list cells with observed
decoration-only uses. Each entry identifies the affected decorations and
rooms. `unproven` means the trace gives insufficient grounds for retirement.

Sheet edits can be assessed with `--sheet=0F --tiles=02,03,12,13`. The JSON
includes resolved backing streams, private row and world remaps, exact
indexed-art matches, palette-half compatibility and the room entrance used.
Expanded pointer rows are counted separately on each available world plane.
Alternate entrances, overworld maps, sprites, animations and untraced custom
draws require separate checks. `--strict` returns an error for unresolved
sources or skipped rooms.

`dungeon-tile-types` prints the vanilla collision maps the game builds when a
room loads on a new file: COLMAPA (`$7F2000`, from BG1) and COLMAPB
(`$7F3000`, from BG2), 64x64 bytes each, from the room's drawn tilemaps and
its blockset's tile attribute table (`$7EFE00`). Pits are type `0x20`.
`matches` lists each cell of `--type` (default `0x20`) with the tile word it
came from. The ZScream custom collision map is not merged in; see
`custom_collision_cells` and `dungeon-list-custom-collision`. Run it on the
patched ROM when the patch changes tile types. `dungeon-render
--overlays=tiletype` paints the same pits (red: upper map, orange: lower map
only). Pot-item and key-drop indicators are an editor aid, so `dungeon-render`
draws them only with `--overlays=items`.

`dungeon-render --object-plan <plan.json>` previews object changes in detached
RAM through the normal room save planner and renderer. It writes only the PNG;
the ROM and project stay unchanged. Pass the original `--project-context` for
project objects, palettes and graphics layout. Existing `--entrance` and
`--graphics-entrance` options still select the render context. A manifest with
declared `copy_on_write` object-stream space is required if the edited stream
needs relocation; the loaded project's manifest is used unless `--manifest`
is supplied. No raw ROM addresses are accepted.

`dungeon-room-states` lists the named states a room-state manifest gives a
room (for example `low` and `high` water): the save-RAM bit condition for
each, where its object stream and collision run list come from (a file, or
`native` for the saved room), and whether it decodes. The manifest defaults to
`Dungeons/room_states.json` in the project code folder; `--state-root` is the
folder its file paths are relative to. The command exits non-zero and names
the room and state when one cannot be decoded.

`dungeon-render --room-state <name>` renders that state from its own object
stream in detached RAM; the ROM file is not written. With it,
`--overlays=collision` shows the state's collision and `--overlays=water`
tints each cell by water class: dry (no tint), shallow, deep, dive, or unknown
for a water-related cell the classifier cannot name.

```json
{
  "version": 1,
  "room": 70,
  "rom_sha256": "<exact loaded ROM payload SHA-256>",
  "edits": [
    {"op": "append", "object": {"id": 5, "x": 45, "y": 3, "size": 0, "list": 0}},
    {"op": "append", "object": {"id": 5, "x": 49, "y": 3, "size": 0, "list": 0}}
  ]
}
```

`rom_sha256` hashes the loaded ROM payload. If normal CLI loading strips a
512-byte copier header, exclude that header when calculating this hash; the
unchanged file's full SHA-256 is a different identity in that case.

All numeric plan fields are JSON integers. Coordinates use Tile8 cells; `list`
is the stored object list (0–2), not a rendered background. Optional
`object_stream_sha256` pins the complete encoded stream. `replace` and `remove`
also require an original stream `index` and an exact `before` object with the
same five fields; `replace` supplies the new `object`. Indices match
`dungeon-describe-room` and exclude special-table objects. Multiple edits refer
to original indices, so removing one object does not shift subsequent targets.
Stale identities, mismatched objects, invalid encodings and output paths that
alias the ROM, plan or supplied manifest fail before writing the PNG. A render
preview does not establish in-game collision, passage or progression.

`dungeon-apply-object-plan` consumes that same JSON schema and stages that same
single-room image. It reports `edit_count`, `objects_before`, `objects_after`,
`source_stream_sha256`, `write_ranges` and `rom_file_written`. It defaults to a
dry run, with no ROM output:

```sh
z3ed --rom private-room.sfc dungeon-apply-object-plan --room 0x46 --object-plan plan.json --manifest manifest.json
```

Adding `--write` persists the staged image once through normal Save, requires a
backup, and verifies disk reopen against the exact preview image. Write mode
requires a clean file-backed ROM whose current file still matches the loaded
bytes. Native overworld storage and manifest ownership remain fenced. Explicit
manifests must define `copy_on_write` object-stream allocation; otherwise the
loaded project's manifest is used. `--alloc-range` is unsupported so render
and apply use the same allocation plan. Real Oracle ROM writes require the
project's separate approval for the named target; a successful dry run does
not authorize them or qualify gameplay.

`dungeon-import-custom-collision-json` compares decoded room maps before
writing. Replaying an exact source reports zero `changed_rooms` and
`write_status`/`save_status` as `not-needed`; it does not create a backup or
save the active ROM after comparison. `--sandbox` still materializes its copy
before the comparison.

`dungeon-place-sprite` is a dry-run unless `--write` is supplied. Both modes
plan the actual sprite save and reload its result on a detached ROM. A shared
or full stream requires a manifest defining `dungeon_stream_regions.sprites`
with `copy_on_write` and allocator-owned space. Protected payload and pointer
writes are blocked. The result reports `storage_strategy`, the source and
planned stream PC offsets, and exact half-open `write_ranges`. Write mode uses
a required backup and rolls back the caller's ROM if saving fails.

Sprite subtype values whose low three bits are 7 select the overlord format;
they require an overlord ID (`0x01`-`0x1A`). In particular, an `0xA3` cart with
subtype 7, 15, 23, or 31 is refused. Sprite-list terminators and hidden key
markers are also refused as ordinary placements. This validation does not
renumber cart tracks or change the game engine.

`dungeon-place-object` is a dry-run unless `--write` is supplied. Both modes
execute the same immutable capacity preflight. In-place edits can proceed
without a manifest, but a shared or growing object stream fails closed unless
an explicit manifest defines `dungeon_stream_regions.objects` with the
`copy_on_write` strategy and allocator-owned space. The manifest remains an
ownership guard: protected current-stream, allocation, object-pointer, or
door-pointer writes are rejected before either dry-run or write can mutate ROM
bytes.

`dungeon-remove-object` uses the same dry-run, manifest, allocator, backup, and
transaction path. It requires the stream index plus the expected ID,
coordinates, size, and layer so stale automation fails before mutation.
The command rejects table-backed objects. On native-layout ROMs, removing a
stateful chest object also drops that chest's record from the global chest
table in the same write, so the remaining chests keep their items. Legacy
layouts still refuse chest removal.

`dungeon-set-chest-item` changes the receipt byte of the Nth chest record of a
room (index order = chest object order). `--expect-item` is a compare-and-swap
guard. `dungeon-prune-chest-rows` drops records that no chest object can open
(records beyond a room's chest-object count). Both are dry-runs unless
`--write` is supplied, and both reopen the candidate image and compare every
room's chest records before saving. `dungeon-doctor` reports
`chest_orphan_rows` (records with no chest object) and
`chest_object_without_row` (chest objects with no record).

`dungeon-set-door-type` changes only the fixed-width type byte of an existing
door selected by exact tile coordinates. It is a dry-run unless `--write` is
supplied. The command requires the expected current type as a compare-and-swap
guard and an object-stream manifest using `copy_on_write`. Before either mode
succeeds it verifies the runtime and manifest pointer tables agree, inventories
all 296 object pointers, rejects selected-stream aliases/overlaps and any other
room door pointer into that stream, cross-checks the room model against the raw
door-pointer entry, and checks the exact one-byte write against manifest
ownership. Write mode uses a one-byte write fence, required backup, pre-save
model/raw readback, and atomic ROM replacement. The focused unit test
independently reopens the saved ROM and validates the persisted door.

Use `dungeon-describe-room` first to discover each door's exact `tile_x`,
`tile_y`, `index`, and raw `type_id`. Pass those tile coordinates and
`type_id` to `dungeon-set-door-type`; the command reports the matched index and
old/new symbolic names but never selects a door by display-name text.

`dungeon-list-pot-items` reports each existing entry's zero-based stream
`index`, raw `position`, tile coordinates, item ID, and item-byte PC/SNES
address. `--pair-liftables` adds the room's `$0500`/`$0540` list from the same
vanilla load replay `dungeon-tile-types` uses (new-file state): each slot's
attribute (`0x70` + slot; only slots 0-15 are liftable), kind, `$0540` word,
plane, tile and source object. Lifting a pot (or the first segment of a big
gray rock) reveals the row whose low 15 bits equal that word, so each row gets
a `pair_status`: `paired`, `unreachable_slot`, `extra_bits` (same tile and
plane, other bits set), `plane_mismatch`, `off_anchor` (inside a pot or rock
but not its top-left word), `non_revealing_target` (a peg or block), or
`orphaned`. Pots and rocks without a row report `no_drop_row`. Each slot's
`draw_routine` is `vanilla` or `hooked` (the ROM's dispatch entry differs from
the routine the replay models, so its type may differ). Stream objects whose
routine jumps to expanded code are listed in `unmodeled_objects`. A row that
would otherwise be orphaned but lies within four tiles right/down of one of
those objects' origin reports `unmodeled_target`.
`dungeon-set-pot-item` changes only that fixed-width item byte. It is
a dry-run unless `--write` is supplied and requires an exact index plus
expected raw position/item compare-and-swap and a pot-item stream manifest.
The setter's dry-run and write modes inventory the complete manifest pointer
table and fail closed if any room has an invalid or malformed stream. They also
reject selected stream aliases, overlaps, and pointers landing inside the
selected stream, then cross-check the raw three-byte entries, room model, and
`0xFFFF` terminator. Write mode uses a one-byte write fence, required backup,
pre-save readback, and atomic ROM replacement. It does not add, remove,
reposition, or repack pot items.

`dungeon-set-room-property` accepts `layout`/`layout_id` values `0`-`7` and
`floor1`/`floor2` values `0`-`15`. These properties are persisted in the
two-byte object-stream header with per-field read/modify/write; unrelated bits
and the object payload remain unchanged. A shared stream requires the same
manifest-backed `copy_on_write` capability described above. The manifest is
optional for compatibility, but when supplied it is enforced for every
supported property before mutation. Palette, blockset, spriteset, effect, tag,
and hole-warp changes validate the complete serializer footprint: the selected
room's 14-byte header and its two-byte message ID. Successful non-mock writes
require a completed destination backup before replacement.

`--property bg2 --value 0`-`7` sets the BG2 mode in header byte 0 bits 5-7 and
keeps the dark-room bit and collision mode. A room with deep water needs a
nonzero value: with `0` the game treats the water as a drop to the floor below
and Link never starts to swim.

The collision and water-fill JSON import commands validate without mutation
when `--dry-run` is present. Without it, they immediately save the active ROM
with a required backup. `--sandbox` redirects that save and backup to the
sandbox copy; the source ROM and its directory remain unchanged. `--mock-rom`
is an in-memory test mode and is rejected when combined with `--sandbox`.
`--report` is accepted only with a non-sandbox `--dry-run`; write-mode and
sandbox imports reject it before ROM or sandbox work. Report paths must not
alias the active ROM, including through symlinks or hardlinks. Reports are
staged in exclusive same-directory temporary files and published with
rename/replace after a final path-identity check. Collision/water JSON exports
use the same ROM-alias checks; when `--out` and `--report` are published
together, a partial publication is rolled back before the command returns.
Exports may use `--sandbox`; their explicit `--out` and `--report` artifacts
must remain separate from both the sandbox ROM and its source ROM.

When `--spawn` is set, the ID must be `0x00`-`0x06`. Both entrance commands
report the dedicated spawn fields (`quadrant`, `overworld_door_tilemap`, and
the linked regular `entrance_id`) and omit the regular-entrance-only `door`
field.

Example:
```bash
z3ed dungeon-describe-room --room=0x05 --rom=zelda3.sfc
```

Add `--include-objects` for a read-only `objects` array in ROM-stream order.
Each record reports hexadecimal `object_id`, `subtype` (`1`, `2`, or `3`),
`x`, `y`, `size`, and zero-based `stream_index`. The reported `object_count`
then equals the array length. Lightable torches and pushable blocks are omitted
because they come from separate global tables rather than the encoded room
object stream. Without the flag, the legacy output and count are unchanged.

### Overworld Commands

Revision-5 native page Tile16 ROMs (Lyra layout) are refused unless admitted.
Admission comes from `--experimental-page-tile16`, a saved project with
`experimental_page_tile16=true` whose backing ROM matches, or the environment
variable `YAZE_EXPERIMENTAL_PAGE_TILE16=1` (exactly `1`; other values are
ignored). The variable has the same effect as passing the flag on every command:
writes still need `--write` (and `--allow-project-rom` for a project ROM), and
commands that name the flag explicitly, such as `--native-source` imports and
`overworld-apply-endpoint-plan`, still require it. `proposal-preview` reads
hash-checked private copies, so the project's saved setting is enough there.

- `overworld-describe-map --screen <hex>`
- `overworld-get-tile --map <hex> --x <area_tile_x> --y <area_tile_y>`
- `overworld-set-tile --map <hex> --x <area_tile_x> --y <area_tile_y> --tile <hex> [--write] [--allow-project-rom]`
- `overworld-set-tiles --changes <file.json|json> [--write] [--allow-project-rom]`
- `overworld-set-gfx-slot --map <hex> --slot <0-7> --sheet <hex> --output <new-rom> [--write] [--allow-lyra-layout-writes]` (one static graphics-group slot; maps $00-$9F also update the same byte of the legacy pool table at PC 0x140480; dry-run unless `--write`, `--output` must be a new file)
- `overworld-tile16-define --rom=<image> --defs=<file.json|json> [--out=<copy.sfc>] [--asm-root=<dir>] [--alloc-from=<hex>]`
- `overworld-walk --map=<hex> [--walkable=00,22,48,64,65] [--bushes] [--min-cells=40] [--points=<file.json|json>] [--from=<name,...>] [--png=<out.png>]`
- `overworld-board --maps=<hex,...> (--before=<rom> | --before-maps=<hex,...>) --out=<board.png> [--crop=x,y,w,h] [--labels=BEFORE,AFTER] [--highlight=outline|fill|none] [--max-changes=256]`
- `overworld-find-tile --tile <hex> [--map <hex>] [--world <light|dark|special>]`
- `overworld-list-warps [--screen <hex>]`
- `overworld-list-sprites [--screen <hex>] [--phase <0|1|2>]`
- `overworld-list-items --map <hex>`
- `overworld-get-entrance --entrance <hex> [--experimental-page-tile16]` (read-only; the flag admits a revision-5 native page Tile16 ROM for inspection)
- `overworld-tile-stats [--map <hex>] [--world <light|dark|special>] [--tile <hex> [--details]] [--top <n>]`
- `overworld-tile16-workspace --map <hex> [--terrain-catalog <file>] [--biome-catalog <file>] [--scratch <file>] [--include-biome] [--include-scratch] [--catalog <file>]`
  emits one agent JSON packet (free/used/pinned, material tags, duplicate
  groups, optional biome + scratch). Contract:
  `docs/public/reference/tile16-workspace-agents.md`.
- `overworld-tile16-refs [--overlay-asm <file.asm>] [--free [--asm-root <dir>]] [--pins <pins.json>]`
- `overworld-render --screen <hex> --out <file.png> [--overlays <list>] [--phase <0|1|2>] [--scale <float>]`
- `overworld-tile16-catalog --map <hex> [--scope map|area|world|all|unused] [--out-json <catalog.json>] [--out-png <sheet.png>]`
- `overworld-add-sprite --screen <hex> --phase <0|1|2> --id <hex> --x <tile> --y <tile> [--replace-index <n>] [--write]`
- `overworld-move-sprite --screen <hex> --phase <0|1|2> --index <n> --x <tile> --y <tile> [--id <hex>] [--expect-id <hex>] [--write]` (`--id` changes the sprite in place and keeps its placement identity)
- `overworld-remove-sprite --screen <hex> --phase <0|1|2> --index <n> [--expect-id <hex>] [--write]`

Example:
```bash
z3ed overworld-describe-map --screen=0x40 --rom=zelda3.sfc
```

#### Native endpoint plans

`overworld-apply-endpoint-plan --plan <json> --plan-sha256 <sha256> --output <new-rom> [--experimental-page-tile16] [--write]` stages existing live entrance/return rows through the native model and verifies a cold reopen. It is a dry run unless `--write` is present. Output must be a new file; input ROM, native payloads and authoring identities remain unchanged. Revision5 requires explicit experimental admission. Non-native ROMs, hole/deleted rows, new bindings, relocated endpoint tables, and metadata changes are outside this command.

The JSON has exactly `schema` (`yaze.overworld-endpoint-plan.v1`), `source_rom_sha256` (whole headerless input SHA256), `entrance_layout` (`legacy129` or `expanded256`), `entrances`, and `returns`. Each list contains unique existing rows with exactly `row`, `expected`, `expected_crc32`, and `value`. JSON IDs/coordinates are integers, not hex strings. `--plan-sha256` authenticates the exact JSON file bytes.

Entrance `expected` contains `map_word`, `position`, `entrance_id`. Return `expected` contains `room`, `map`, `vram`, `scroll_y`, `scroll_x`, `player_y`, `player_x`, `camera_y`, `camera_x`, `scroll_mod_y`, `scroll_mod_x`, `door_type_1`, `door_type_2`. All fields are required. The CRC is lowercase eight-digit IEEE CRC32 of those fields in the listed order, each little endian: entrance widths2/2/1; return widths2/1/2/2/2/2/2/2/2/1/1/2/2. Complete preimages and the source SHA are checked before publication.

Entrance `value` contains `map_id`, `x`, `y`, `entrance_id`. Return `value` contains `map_id`, `x`, `y`, `scroll_mod_y`, `scroll_mod_x`, `door_type_1`, `door_type_2`; its room stays unchanged. `map_id` is the destination parent area. `x`/`y` are world pixels0..4095; entrances must be tile aligned. The existing model derives encoded position, scroll and camera. Other byte/word fields must fit their stored width. Unknown fields, incomplete preimages, duplicate rows and an unchanged batch are refused. The exact planner-derived byte fence protects every unrelated endpoint, map, profile, actor, dictionary and authoring metadata record.

```bash
z3ed overworld-apply-endpoint-plan --rom=private-input.sfc \
  --plan=endpoint-plan.json --plan-sha256=<exact-plan-sha256> \
  --output=new-private-output.sfc --experimental-page-tile16 --format=json
# Add --write only to publish the already reviewed plan to that new path.
```

#### Overworld tile coordinates
IDs (`--map`, `--screen`, `--tile`) are hex. `--x`/`--y` are decimal tile16
coordinates (a `0x` prefix selects hex) relative to the top-left of the
screen's parent area: 0-31 on a small area and 0-63 on each doubled axis of a
large, wide, or tall area (`overworld-describe-map` reports `area_tiles`).
A child screen of a large area resolves to its parent, so `--map 0x41 --x 40`
and `--map 0x40 --x 40` name the same tile. Output reports the resolved
`parent_area`, the `screen` holding the tile with `screen_x`/`screen_y`
(0-31), and `world_x`/`world_y` (editor canvas tile). `overworld-find-tile`
matches carry the same `x`/`y`, so they can be passed straight back.

`overworld-tile-stats` counts tile16 placements in the loaded world grids.
With a native 192-map layout the special world includes the tail screens
`$A0`-`$BF`, for both this command and `overworld-find-tile`.
Each screen is one 32x32 block of 1024 tiles, so a multi-screen area appears
as its screens, each with its `parent_area`. Output: `screens_scanned`,
`total_tiles`, `unique_tiles`; `worlds` (screens, total and unique tiles per
world); `screens` (unique tiles and the most placed `top_tile` per screen);
and `tile_counts`, most placed first, with the number of `screens` using each
tile (`--top`, default 32; `0` lists every tile). `--map` (or `--screen`)
limits the scan to one screen and `--world` to one world. `--tile` adds a
`tile` total and a `tile_count` per screen; use `overworld-find-tile` for
positions.

`--details` (with `--tile`) also describes the definition and how each screen
draws it. `tile.quadrants` lists the four raw `word`s with `tile8_id`,
`palette`, `priority` and `flip_x`/`flip_y`, plus the raw `tile_type` byte from
the ROM's Tile8 type table (`unresolved` when the Tile8 is outside that table;
it is not a walkability verdict). `tile.source_groups` groups the screens that
place the tile by the graphics source of each quadrant (`kind`, `slot`, and for
a sheet its `sheet`, `sheet_override` and `palette_half`). More than one group
means the same words draw different art on different screens. A screen with its
own native appearance resolves through itself, any other screen through its
parent area. Sources are ROM sheets: `graphics_preview` is `not_applied`; use
`overworld-terrain-catalog` with a project for preview transfers.

```bash
z3ed overworld-tile-stats --tile=0x0422 --details --world=light --rom=copy.sfc --format=json
```

`overworld-tile16-refs` lists the Tile16 IDs that overworld overlays draw by
number. It decodes the ZSCustomOverworld overlay stream of each map `$00`-`$9F`
(24-bit pointers at PC `$077677`; `LDA #imm16`, `STA abs`, `STA abs,X`, `INC A`,
ending in `RTL`) and fails on any other opcode. `--overlay-asm` adds the
`LDA.w #$hhhh` immediates below `$1000` from overlay ASM source, attributed to
the preceding label. Output: `stream_ids`, `asm_ids`, `referenced_ids` and
`references` (each `tile16`, its 8-byte `definition` from PC `$1E8000`, and
`users` such as `ov1B`).

`--free` replaces `references` with `free`: IDs `$000`-`$FFF` that no
overworld screen places (the same scan as `overworld-tile-stats`) and no
overlay references. `--asm-root` also excludes every `#$0hhh` constant in the
`.asm` files under a directory (dot-directories skipped), a conservative guard
for IDs that code writes by number. Pick new Tile16 art IDs from this list.

`--pins` compares each referenced ID with a pin file in the Oracle of Secrets
`Data/overlay_tile16_pins.json` format (`{"tile16": {"611": {"def": "<16 hex>"}}}`)
and reports `pins.matched`, `pins.changed` and `pins.unpinned`. The command
exits non-zero when a pinned definition changed.

```bash
z3ed overworld-tile16-refs --overlay-asm=Overworld/overlays.asm --pins=Data/overlay_tile16_pins.json --rom=copy.sfc --format=json
z3ed overworld-tile16-refs --overlay-asm=Overworld/overlays.asm --free --asm-root=. --rom=copy.sfc --format=json
```

`overworld-set-tile` is dry-run by default. Both modes rebuild the tile32 table
and compressed screens exactly as the editor's overworld save does (tile16
definitions are untouched), fail closed if a changed byte falls outside the
overworld save regions (`bytes_outside_save_ranges`), reload the result, and
fail with `DATA_LOSS` unless every world's tile grid reads back with only the
requested change. The output reports `changed_bytes`/`changed_ranges`; the
tile32 table is rebuilt, so one tile can move ~100 KB on an expanded ROM. `--write` then saves with a
required backup and checks the file matches the verified image. It refuses a
ROM inside an Oracle of Secrets checkout unless `--allow-project-rom`.

```bash
z3ed overworld-get-tile --map=0x40 --x=40 --y=10 --rom=copy.sfc
z3ed overworld-set-tile --map=0x40 --x=40 --y=10 --tile=0x0255 --rom=copy.sfc
```

#### `overworld-set-tiles`
Batch form of `overworld-set-tile`: one transaction, one save and one backup.
`--changes` is a JSON array (inline or a file) of
`{"map", "x", "y", "before"?, "after"}`. `map`, `before` and `after` take hex
strings or integers; `x`/`y` are area tile coordinates of the parent area, as
for `overworld-set-tile`. Every entry is resolved and checked before anything
changes: a bad entry or a `before` that does not match the current tile16
refuses the whole batch. Dry run by default; the readback comes from a fresh
reload. Same save-range, `DATA_LOSS` and `--allow-project-rom` rules as
`overworld-set-tile`.

```bash
z3ed overworld-set-tiles --rom=copy.sfc \
  --changes='[{"map":"0x58","x":12,"y":20,"before":"0x0F2B","after":"0x0FFA"}]'
```

#### `overworld-tile16-define`
Writes tile16 definitions. `--defs` is a JSON array (or `{"tiles": [...]}`);
each entry has `id` (hex or `"auto"`), `quads` (four tile8 quadrants in
TL, TR, BL, BR order, each a raw word or `{char, pal, pri, h, v}`), an
optional four-word `before` guard, and an optional `name`.
Every problem (parse, range, duplicate id, `before` mismatch, no free id) is
collected and refuses the whole batch. `"auto"` takes the lowest free tile16
ids at or above `--alloc-from`, using the `overworld-tile16-refs --free` scan
(pass `--asm-root` so overlay references count as used). Dry run by default;
`--out` writes a verified copy and refreshes the Lyra CRCs on Lyra images.

#### `overworld-walk`
Floods the walkable tile8 cells of a whole area (small, large, wide or tall;
any child screen resolves to its parent) from the collision table. Cells whose
collision type is in `--walkable` are open; `--bushes` also opens type `$50`.
Components are 4-connected; ones smaller than `--min-cells` are not listed.
Each component reports its cell count, bounds and the tile16 span it touches
on each area edge. Entrances, exits, holes and `--points` (`[{name, x, y,
map?}]`, area tile16 coordinates) are attached to the components under or
around their tile. `--from` names seeds and marks every item as reachable or
not; entrances and exits are named `entrance:<index>` and `exit:<index>`.
`--png` draws the components over an area render. Read only.

```bash
z3ed overworld-walk --rom=copy.sfc --map=0x58 --bushes --from=entrance:12 --format=json
```

#### `overworld-board`
Renders the same areas from two sources side by side in one PNG: the loaded
ROM is the after panel (right), and the before panel (left) is a second ROM
(`--before`) or other maps of the loaded ROM (`--before-maps`). Areas are
placed on one canvas by their world screen position; all maps must be in one
world, and both sides must make the same canvas size. `--crop` picks a box in
canvas pixels. Tile16 id changes get a red box, tiles with the same id but
different pixels (graphics or palette changes) an orange one, and yellow lines
mark area seams. The JSON lists changes in the `overworld-set-tiles` shape,
addressed to the before maps, so a cropped diff can be replayed. Read only;
`--out` may not alias either ROM.

```bash
z3ed overworld-board --rom=after.sfc --before=before.sfc --maps=0x58,0x5A \
  --crop=448,256,800,656 --labels=before,after --out=board.png
```

#### Sprite phases
The game keeps one overworld sprite list per game state ("phase"):
`0` = beginning, `1` = first part, `2` = second part. Vanilla picks them by
`$7EF3C5` (< 2, 2, >= 3) and only has phase-0 lists for the Light World.
ZSCustomOverworld v3 gives every phase 160 entries. Oracle of Secrets
(`LoadOverworldSprites_Interupt` + `Oracle_CheckIfNight`) uses phase 0 for
GameState 0-1, phase 1 for GameState 2 in daytime, and phase 2 at night
(GameState >= 2) or at GameState 3.

`overworld-list-sprites` still lists every phase by default; each entry now
carries `phase`, `phase_name`, `list_index`, and `tile` (16px units within the
parent area). `--phase` filters. `--screen` of a child resolves to its parent.

#### `overworld-render`
Renders the whole area containing `--screen` from current ROM data. A child of
a large, wide, or tall area resolves to its parent. `--out` (alias `--output`)
must not alias the ROM. Overlays: `sprites`, `entrances`, `exits`, `holes`,
`items`, `grid`, `all` (`all` excludes `grid`). Labels: sprite ids in hex
(`<phase>:<id>` when every phase is drawn; phase 0 green, 1 red, 2 blue),
`E<entrance>`, `X<exit room>`, `H<hole entrance>`, `I<item>`. JSON output lists
every marker with area-local pixel coordinates.

```bash
z3ed overworld-render --rom=copy.sfc --screen=0x41 --out=/tmp/ow40.png \
  --overlays=all --phase=1
```

#### Inspect a compiled overworld

Pass the authoring project, the built cartridge and its Build receipt together.
The same flags work with `oracle-render` when its channel supports both commands.

```bash
z3ed overworld-render --rom="$run" --project-context="$project" \
  --compiled-build-receipt="$receipt" --screen=0x8E --scale=2 \
  --out=sky.png --format=json
z3ed overworld-tile16-catalog --rom="$run" --project-context="$project" \
  --compiled-build-receipt="$receipt" --map=0x4D --scope=map --limit=0 \
  --out-json=tiles.json --out-png=tiles.png --format=json
```

Both readers use the project’s palette addresses and the verified cartridge’s
sheet pixels. For special maps with resident graphics the readers use the
Build's verified symbols to find the cartridge's transfer table, per-page
display words, palette and first animation frame. The catalog retains the
original Tile16 identity and collision types. Check `compiled_build.resident_graphics`
for the physical pages and transfer counts. A red `NO ROW` (or `X` on smaller cards) and a quadrant source
of `unmapped_resident` mean the selected page has no terrain drawing for that
ID. The catalog preserves its usage and collision and excludes it from
`--palette-safe=on`. Check the neighboring page separately.
External graphics previews stay
off even when this native drawing data is present. Omit `--source-root`,
`--write` and `--sandbox`. Keep the exported files distinct from each other and
from the input files. With an ordinary editable ROM, omit the Build receipt to
retain the normal project identity and preview checks.

For a Dev Build published from an isolated compiler folder, keep the matching
native Save, the published receipt and the retained compiler snapshot together.
A later Save or Build can invalidate the pair. Rebuild from the current Save
if verification fails. The JSON `compiled_build` object identifies the selected
inputs, whether the native Save was verified, and the source of graphics.
The export describes the editor’s interpretation of those bytes. Check the
loaded graphics in play when the game selects sheets or palettes at runtime.

#### Review the same compiled area in the editor

Use a new PNG path and a new preview directory for each export. A single
request for a child page includes the whole area. The following example
uses the eastern page of a wide area.

```bash
z3ed overworld-render --rom="$run" --project-context="$project" \
  --compiled-build-receipt="$receipt" --screen=0xA1 \
  --out=built.png --preview-out=village-view --format=json
z3ed overworld-render --rom="$base" --project-context="$project" \
  --graphics-preview=village-view/preview-v1.json --screen=0xA0 \
  --out=editable.png --format=json
```

Use the same saved base for the second command. Compare the PNGs before
using the preview for layout work. The preview carries per-page palette and
Tile16 display words, exact 4bpp character runs and animation frame zero.
Byte-identical character runs share a file. Unused character slots stay
untouched. The manifest records the Build identity and marks the transfers
`compile_resident: false`. It is a static review resource. Existing graphics
sources remain authoritative. A page without resident graphics rejects this
export. Use ordinary `overworld-render` on such pages.

#### Compare an entrance to a room-state review

`dungeon-render` and `dungeon-action-review` accept the same published Dev Build
as the map readers. The native Save, retained compiler copy and published
output must agree. Use the entrance actually taken. Action review samples
both collision planes and always marks gameplay unverified.

```bash
z3ed dungeon-render --rom="$run" --project-context="$project" \
  --compiled-build-receipt="$receipt" --room=0x028 \
  --graphics-entrance=0x25 --output=entry.png --format=json
z3ed dungeon-export-room --rom="$base" --project-context="$project" \
  --room=0x036 --objects-out=flooded.bin --format=json
```

`--objects-out` writes the complete inspected object stream to a new
`.bin` file and reports its length and SHA-256. This includes list
delimiters and door data. It does not select a runtime variant. Compare
the bytes with the selected Build and the state handler before attaching a
copy to an isolated review. Keep the project ROM and source streams intact.

#### Overworld sprite edits
`overworld-add-sprite`, `overworld-move-sprite`, and `overworld-remove-sprite`
edit exactly one phase list of one parent area. They are dry-run by default and
print the list before/after, exact duplicate entries, the pointer slot, and
every PC/SNES byte range to be written. The planner changes as few bytes as
possible:

- `in-place`: the list is not shared and does not grow.
- `grow-in-place`: the bytes after the list are unreferenced by any pointer.
- `relocate`: the list is copied to an unreferenced run and only this slot's
  pointer changes (other slots sharing the old list keep it).
- refused (`RESOURCE_EXHAUSTED`): no unreferenced run fits; nothing is written.

The region ends at the room sprite pointer table (`$09:C298` operand), which
ZScream may move below `$09:D62E`. `--replace-index` swaps an entry for the new
sprite in one edit. `--write` applies through the fenced sprite writer, saves
with a required backup, reopens the file, and fails with `DATA_LOSS` if the list
does not read back or any byte outside the plan changed. `--write` refuses a ROM
inside an Oracle of Secrets checkout (`Roms/` next to `Oracle_main.asm`) unless
`--allow-project-rom` is given.

On a native overworld ROM, every tracked sprite, entrance and return uses one of
255 placement slots. A deleted sprite keeps its slot until the ROM is saved and
reopened, so Undo can restore it. `placement_slots_total` and
`placement_slots_available` report the table after the edit, and
`placement_slots_warning` appears when 16 or fewer slots are left. The table only
records placement IDs for Yaze. With no slot left, a new sprite is still added,
without an ID, and can be moved, changed and removed like the sprites the game
came with. The real limits are 128 sprites in one list and the space for the
lists. Adding still fails with `RESOURCE_EXHAUSTED` when either is full.

Sprite lists for maps `$00-$9F` also share one fixed block of ROM.
`main_sprite_bytes_total` and `main_sprite_bytes_available` report it, with
`main_sprite_bytes_warning` at 64 bytes or fewer. A sprite takes 3 bytes, and
identical lists are stored once, so making the day and night lists of a map
differ stores that whole list again.

### Review a queued proposal

`proposal-preview` shows a queued private ROM as pictures. It needs no open
editor and reads the project, the queue and the ROMs without changing them.

```bash
z3ed proposal-list --project MyProject.yaze --queue --format json
z3ed proposal-preview --project MyProject.yaze --id rom-1234 --out /tmp/rom-1234
```

`--out` must be a new or empty folder outside the proposal queue. The command
writes the following files.

- `map-XX.png` for each changed overworld area, with the baseline on the left
  and the private ROM on the right. A large area gets one picture, named after
  its parent map.
- `preview.json`, which lists the changed maps, a one-line `summary` and every
  change for each one, the picture files and any render warnings.

It stops when either ROM is missing or no longer matches the SHA-256 recorded
with the offer. `live_rom.status` in `preview.json` says whether the project
ROM is still the baseline: `same_as_baseline`, `same_as_private`,
`changed_since_baseline`, `missing` or `unreadable`.

Only overworld maps are drawn. `not_compared` lists what the pictures do not
cover, so a private ROM with only dungeon or code changes has no pictures.
When the project selects source graphics, both sides use them, so changes a
private ROM makes to those graphics are not shown.

`proposal-open --id` opens a queued entry of any kind in the project that is
already open in yaze. The active project stays open. Choose **Pictures** beside
**Maps** for a side-by-side preview, then return to **Maps** to review edits.

```bash
z3ed proposal-open --project MyProject.yaze --id rom-1234
```

Add `--kind` to either command when two kinds of proposal share an ID.

### Graphics Sheet Commands
- `gfx-catalog-search --catalog <catalog.json> --query "minish pillar" [--limit 1..100] [--format json|text]`
  searches the metadata of one v1 Yaze references or MCGFX objects catalog
  without a ROM. As in Graphics → Art Catalog, all whitespace-separated terms
  must occur, in any order, ignoring ASCII case. Try an exact ID or combine
  game, material, source sheet and object. The default limit is 20.
  JSON includes the total matches and whether the results were truncated.
  Verify the original source, page hashes, bpp and actual consumers in the
  editor before transfer. A metadata match grants no resource allocation.
- `gfx-sheet-inventory [--reserved <ids>] [--flagged <ids>] [--labels-csv <file>] [--out <file.json>]`
  lists all 223 sheets with storage, empty 16x16 blocks, reserved/flagged
  state, and the blocksets, spritesets, overworld areas and rooms that use
  each sheet. Reserved and flagged sheets also come from the project's
  `[graphics_sheets]` section (`--project-context`) and the hack manifest.
- `game-primitive --kind tile16|sheet|chr|object|sprite|palette|overlay --id <hex> [--chr 0-63] [--map <hex>] [--room <hex>] [--world lw|dw|special] [--include-tile16] [--include-room-objects] [--full-consumers] [--examples <file>]`
  joins existing indexes into one agent card (`safe_to_edit`, `hard_stops`,
  consumers, collision/interaction, examples). Contract:
  `docs/public/reference/game-primitives-agents.md`.
- `gfx-sheet-workspace --sheet <hex> [--world lw|dw|special|dungeon] [--include-tile16] [--include-room-objects]`
  lists one sheet's consumers: overworld areas, subscreens, spritesets, dungeon
  room blocksets, and engine/reserved rows. `shared_sheet_domains` greater than
  1 means the same CHR feeds more than one of overworld, dungeon, sprites, and
  engine UI. `--include-tile16` adds overworld Tile16 ids and overlay stream
  users that pin those tiles. `--include-room-objects` loads rooms on the sheet's
  room blocksets and lists unique object / liftable ids (capped).
- `graphics-doctor [--sheet <id>] [--verbose] [--headroom] [--manifest <path>]`
  checks pointers, decoded sizes, overlapping sheets and group-table references;
  `--headroom` reports per-sheet stored/slot/slack bytes, sheets at `>= 90%` of
  the 1,541-byte LC-LZ2 ceiling, and free bytes / largest gap per
  `graphics_sheet_regions.allocation_regions`.
- `gfx-sheet-window-upgrade (--dry-run | --write --out <rom>)` upgrades the
  `$0F:FED0` per-world `$DF-$FE` sheet window (OOSG) from version 1 to 2:
  a fifth window world, `minish` (4), plus a world-select block naming the
  world each overworld map `$00-$BF` reads and up to 32 dungeon-room
  overrides. Every map and room keeps the world it read before. Refused when
  the bytes after the version 1 tables are in use.
- `gfx-sheet-window-set-world (--map <id> | --room <id>) --world <lw|dw|special|dungeon|minish|0-4> (--dry-run | --write --out <rom>)`
  assigns a map or room to a window world (version 2). Maps cannot read
  `dungeon`; `--world dungeon` on a room removes its override. Authoring
  projects declare the same choices in the source sheet spec's
  `window_worlds` list, which yaze applies when the ROM has no window header.

Example:
```bash
z3ed gfx-sheet-inventory --rom=oos168x.sfc --reserved=0x7B,0x7C --out=inventory.json
```

Project rules (`.yaze` file):
```ini
[graphics_sheets]
reserved_sheets=0x7B,0x7C
flagged_sheets=0xD4,0xD6
reserved_blocks=0x55:0,1;0xC7:15
```

### GUI Automation (requires GUI gRPC server)
- `gui-place-tile --tile <hex> --x <x> --y <y>`
- `gui-click (--target <path> | --widget-key <key>) [--click-type <left|right|middle|double>]`
- `gui-type (--target <path> | --widget-key <key>) --text <text> [--clear-first]`
- `gui-wait [--condition <condition>] [--widget-key <key>] [--timeout-ms <ms>] [--poll-interval-ms <ms>]`
- `gui-assert [--condition <condition>] [--widget-key <key>]`
- `gui-discover-tool [--window <name>] [--type <type>]`
- `gui-summarize-widgets`
- `gui-screenshot [--region <region>]`

## Testing Commands

### `z3ed test-list`
List available tests.

### `z3ed test-run`
Execute tests.

**Syntax:**
```bash
z3ed test-run [--label <label>] [--format json|text]
```

### `z3ed test-status`
Check test execution status.

## Resource & Search Commands

- `resource-list --type <type>`
- `resource-search --query <text> [--type <type>]`
- `message-list`, `message-read`, `message-search --query <text>`
- `message-encode --text <text>`, `message-decode --hex <hex_bytes>`
- `message-export-org --output <path>`, `message-import-org --file <path>`
- `message-export-bundle --output <path> [--range <all|vanilla|expanded>]`
- `message-import-bundle --file <path> [--apply] [--strict] [--range <all|vanilla|expanded>] [--project <path>]` (`--apply` requires the matching project)
- `message-write --id <id> --text <text> --project <path>`
- `message-export-bin --output <path> [--range expanded]`
- `message-export-asm --output <path> [--range expanded]`
- `dialogue-list`, `dialogue-read`, `dialogue-search --query <text>`
- `hex-search --pattern <hex>`

`message-import-bundle --apply` fails closed unless `--project` identifies the
active headerless ROM and provides a loaded Hack Manifest. Before changing
either bank,
the command validates every selected ID, the manifest's vanilla count and
expanded bounds, the vanilla stream's single standalone `[BANK]`, and the
exact half-open ROM write ranges against the project write policy. A command
argument such as `[W:80]` is not a bank switch. A successful apply creates a
required backup, atomically replaces the ROM, reopens it independently, and
reports `readback_verified=true` only after every planned byte matches.
WebAssembly builds reject apply mode because browser storage cannot satisfy
that durability contract.

## CLI Discovery Flow

Use scoped help directly from the CLI:
```bash
z3ed --help
z3ed dungeon
z3ed dungeon-place-sprite --help
```

## Agent CLI

Agent commands are routed through the `agent` subcommand:
```bash
z3ed agent simple-chat --rom=zelda3.sfc
z3ed agent plan --rom=zelda3.sfc
z3ed agent run --rom=zelda3.sfc
z3ed agent diff --rom=zelda3.sfc
z3ed agent test replay tests/gui/recording.json --set room_id=0x12 --set input_text=hello
```

Use `z3ed agent` with no args for a full list of agent subcommands.

## Mesen2 Live Debugging

These commands connect to a running **Mesen2-OoS** instance via the local socket
(`/tmp/mesen2-<pid>.sock`). They do **not** require a ROM argument. The
`debug` alias is the recommended front door (Mesen2 is the default backend).

### `z3ed mesen-gamestate`
Read ALTTP game state from Mesen2.

**Syntax:**
```bash
z3ed mesen-gamestate [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-gamestate
z3ed debug state
```

### `z3ed mesen-sprites`
List active sprites from Mesen2.

**Syntax:**
```bash
z3ed mesen-sprites [--all] [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-sprites
z3ed mesen-sprites --all
```

### `z3ed mesen-cpu`
Read CPU register state.

**Syntax:**
```bash
z3ed mesen-cpu [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-cpu
```

### `z3ed mesen-memory-read`
Read emulator memory.

**Syntax:**
```bash
z3ed mesen-memory-read --address <hex> [--length <n>] [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-memory-read --address 0x7E0020 --length 16
```

### `z3ed mesen-memory-write`
Write emulator memory (hex bytes).

**Syntax:**
```bash
z3ed mesen-memory-write --address <hex> --data <hexbytes> [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-memory-write --address 0x7E0010 --data 01
```

### `z3ed mesen-disasm`
Disassemble code at an address.

**Syntax:**
```bash
z3ed mesen-disasm --address <hex> [--count <n>] [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-disasm --address 0x008000 --count 20
```

### `z3ed mesen-trace`
Fetch execution trace.

**Syntax:**
```bash
z3ed mesen-trace [--count <n>] [--format <json|text>]
```

**Examples:**
```bash
z3ed mesen-trace --count 50
```

### `z3ed mesen-breakpoint`
Manage breakpoints.

**Syntax:**
```bash
z3ed mesen-breakpoint --action <add|remove|clear|list> [--address <hex>] [--id <n>] [--type <exec|read|write|rw>]
```

**Examples:**
```bash
z3ed mesen-breakpoint --action add --address 0x008000
z3ed mesen-breakpoint --action clear
```

### `z3ed mesen-control`
Control emulation state.

**Syntax:**
```bash
z3ed mesen-control --action <pause|resume|step|frame|reset>
```

**Examples:**
```bash
z3ed mesen-control --action pause
```

## AI Integration

AI workflows are available via the `z3ed agent` commands (see **Agent CLI**).

## Global Options

These options work with all commands:

- `--rom <file>` - Specify ROM file to use
- `--sandbox` - Run ROM commands against a sandbox copy
- `--format <json|text>` - Output format
- `--data-format <hex|ascii|both>` - Byte view for read commands
- `--tui` / `--interactive` - Removed (use `z3ed help` and command-scoped `--help`)
- `--list-commands` / `--list` - List all available commands
- `--export-schemas` - Export command schemas as JSON; each command includes a
  JSON Schema `parameters` object derived from its usage string, keyed by flag
  name, and a `positional_arguments` list when its usage takes bare arguments
- `--version` / `-v` - Show version information
- `--self-test` - Run CLI self-test
- `--verbose` - Enable verbose output
- `--quiet` / `-q` - Suppress non-error output
- `--ai_provider <name>` - AI provider (auto, ollama, gemini, openai, anthropic, mock)
- `--ai_model <name>` - Provider-specific model override
- `--gemini_api_key <key>` - Gemini API key
- `--anthropic_api_key <key>` - Anthropic API key
- `--ollama_host <url>` - Ollama host URL
- `--openai_base_url <url>` - OpenAI-compatible base URL (LM Studio: `http://localhost:1234`)
- `--gui_server_address <host:port>` - GUI automation server
- `--prompt_version <name>` - Prompt version override
- `--use_function_calling <true|false>` - Enable Gemini function calling
- `--mesen-socket <path>` - Override Mesen2 socket path
- `--help` - Show help for command
- `--http-port <port>` - HTTP API port (if enabled in build)
- `--http-host <host>` - HTTP API bind address (default `localhost`; this machine only)
- `--http-allow-commands` - Serve `POST /api/v1/command/execute`, which runs any command (off by default)

Environment variable shortcuts for AI providers:
`GEMINI_API_KEY`, `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`,
`OPENAI_BASE_URL`/`OPENAI_API_BASE`, `OLLAMA_HOST`, `OLLAMA_MODEL`.

## Help Output

`z3ed help <command|category>` and `z3ed <command> --help` print the same help.
Help and status output use ANSI color only when the stream is a terminal;
setting `NO_COLOR` or `TERM=dumb` turns it off. Output captured by scripts,
pipes, the HTTP API, and agent tool calls is plain text.

## Exit Codes

- `0` - Success
- `1` - Error (invalid args, missing ROM, failed command, unknown help topic)
