# Dungeon graphics PNG interchange

A dungeon background sheet has eight raw color indices, 0–7. Its visible colors
depend on the room palette, the entrance's main graphics group, and the slot
where it is loaded. Some slots use colors 1–7 of a palette row; others use 9–15.
Raw index 0 stays transparent in both cases.

## Reorder source colors without changing selected artwork

1. Use **Edit Graphics** on a dungeon object or Overworld Tile16. The source
   supplies its actual palette row, half, graphics sheets, and entrance context.
2. Beside the Pixel Editor's color swatches, choose **Reorder**. Choose
   **Current tile** (the initial scope) or **Source pattern** (the source's
   resolved tiles). Click two colors in the **After** row to exchange slots.
3. Review the tile/color counts, then **Apply**. **Cancel** changes nothing.
   Slot 0 stays transparent. One Graphics **Undo** restores both colors and pixels.
4. Use **Return to source** to review the room/map, then File **Save As**.
   Palette and graphics saving must both be enabled in the project's save policy.

This changes the real palette slots and selected indexed pixels together; it is
not a preview-palette adjustment. Other artwork sharing those palette slots or
physical tiles can change. The operation does not clone resources or claim a
complete game-wide usage census.

The operation supports loader-addressed, static 3bpp targets in dungeon and
Overworld sources. Missing mappings, animated/HUD sources, conflicting selected
mappings, stale entrance/sheet assignments, and foreign sessions are refused.
Changing the source while the popup is open requires closing and reopening it.
An older Palette-editor Undo/Redo that conflicts with this edit stays retained
but unavailable until its expected colors are restored; undo the paired edit
in Graphics first.

Headless product checks cover the actual control, one-step Undo/Redo, failed-save
retention, and Save As/fresh reopen on disposable Oracle copies, including the
custom wall-corner pattern in room `$089`. This is not whole-game visual or
runtime qualification.

## Export one sheet with its room colors

In **Graphics → Sheet Browser → PNG export and import**, select **Room background
slot**, the room, and the palette row. The **Loaded slot** menu lists the slots
that use the selected sheet. Choose the intended slot when it appears more than
once. **Export sheet PNG** includes the sheet's unsaved pixel edits. Imports
continue through preview, Apply import, undo, and the normal graphics save path.

When arriving through **Edit Graphics** from a source tile, **Selected source
tile** reuses that target's supplied colors and entrance context directly.
The manual room-slot mode resolves the saved room header and default entrance.

The corresponding CLI workflow is:

```sh
z3ed gfx-export --rom /path/to/base.sfc --sheet 0x12 \
  --palette room-slot:0xE6:2:2 --png /path/to/wall.png \
  --json /path/to/wall.json
z3ed gfx-import --rom /path/to/base.sfc --sheet 0x12 \
  --palette room-slot:0xE6:2:2 --png /path/to/wall.png --dry-run
z3ed gfx-import --rom /path/to/base.sfc --sheet 0x12 \
  --palette room-slot:0xE6:2:2 --png /path/to/wall.png \
  --write --out /path/to/edited.sfc
```

A sheet whose new art compresses larger than its current stream can move only
into graphics free space from the project's hack manifest
(`graphics_sheet_regions.allocation_regions`). Load it with
`--project-context /path/to/project.yaze`; `gfx-import` and `gfx-room-import`
refuse `--project` and `--manifest`, which they do not read. Without a project
context the dry run reports the size refusal and a `hint` field. A dry run whose
write would be refused still prints its preview, then exits nonzero like the
write.

The `gfx-import` dry run also lists in `shared_by` the blocksets, spritesets,
overworld areas and rooms that load the sheet, so an edit to shared art is
visible before the write; `reserved_sheet` appears when the project reserves
the sheet. `--diff-png /path/to/diff.png` writes a 128x96 image: the sheet
before (top), after (middle), and the changed pixels in magenta (bottom).

`room-sprite:<room>:<row>` reads OAM palette `row` of the room. Sprite sheets
that vanilla loads into the high half of a palette (spriteset values `$52`,
`$53`, `$5A`–`$5C`, `$5E`, `$5F`: sheets `0xC5`, `0xC6`, `0xCD`–`0xCF`, `0xD1`,
`0xD2`) get columns 8–15; other sheets get columns 0–7. The output's
`palette_half` field names the half.

`room-slot:<room>:<slot>:<row>` uses destination slots 0–7 (`tile ID / 64`),
not the reversed runtime upload counter. The command refuses a sheet that the
requested slot does not load. Numbers are decimal unless prefixed with `0x` or
`$`. These example IDs describe Oracle's cave sheet; inspect another ROM's
context instead of assuming it uses the same sheet.

The JSON records the physical sheet, roomset override, main group, entrance
provenance, palette row and half, exact RGB colors, and raw-index-to-CGRAM mapping.
An inferred default entrance describes the editor's reconstruction, not a proven
gameplay route. The source sheet excludes animation overlays.

Keep PNGs indexed with values 0–7 for lossless interchange. RGB/RGBA import
requires exact palette colors and does not quantize. When palette entries have
identical RGB values, RGB pixels cannot distinguish those indices; indexed PNG
retains that information. Pass `--project-context /path/to/project.yaze` on imports
to apply the project's protected regions and graphics allocation policy. Writes
use the existing sheet writer and refuse unsupported growth or protection conflicts.

## Project source sheets

Some projects keep sheets as source files listed in the project's graphics source
spec (`source_sprite_sheets.json`); the ROM copy is a build product. `gfx-export`
with `--project-context` exports those from the source file, and `gfx-import`
refuses them. Edit the full 128×32 export (or the sheet text) and import it with
`gfx-sheet-source-import`:

```sh
z3ed gfx-sheet-source-import --project-context /path/to/project.yaze \
  --sheet 0xF9 --text edited.txt --chars 0x24,0x28 --dry-run
z3ed gfx-sheet-source-import --project-context /path/to/project.yaze \
  --sheet 0xF9 --text edited.txt --chars 0x24,0x28 --write
```

The dry run lists each changed 8×8 char with its old and new SHA256. `--chars`
refuses changes to any other char. `--write` saves the source file (text keeps
its layout; PNG keeps its palette), the spec's `decoded_sha256`, and the
project's `source_spec_sha1` together, and refuses if any of them changed since
the preview. Renders with that project read the source directly, so no ROM
rebuild is needed to see the change. To work on a copy, point a separate `.yaze`
at it with `code_folder`; `--source-root <dir>` previews a copy without editing
the project.

## Import donor art with a palette remap

Donor art (for example a ripped GBA tileset with 100+ colors) does not use any
row's exact colors. `--remap-to-palette <spec>` replaces `--palette` and maps
each donor pixel to the nearest color of that one row by RGB distance; alpha 0
stays index 0, and `--transparent-rgb '#RRGGBB'` also sends a baked donor
backdrop color to index 0. `--src-rect <x>,<y>,<w>,<h>` imports a crop of a
larger sheet (whole 16x16 blocks).

```sh
z3ed gfx-import --rom /path/to/scratch.sfc \
  --project-context /path/to/scratch.yaze --sheet 0xF8 --world lw --block 4 \
  --png donor.png --src-rect 48,128,32,32 \
  --remap-to-palette ow-area:0x23:2 --report \
  --remap-preview /path/to/remap.png --dry-run
```

`ow-area:<map>:<row>[:<slot>|low|high]` is an overworld area's composed BG
palette row 0–7 (project palette layout and address overrides apply, so native
overworld ROMs need `--project-context` and are refused without it; other ROMs
resolve the legacy layout and `palette_context.warning` says so). Slots 0, 3, 4 and 5 use the row's
high half; the half follows the BG slot that loads `--sheet` on that map, and a
sheet the map does not load yet needs `:<slot>`, `:low` or `:high`. The same
spec works for `gfx-export --palette`.

An 8x8 tile with more distinct colors (counted in SNES BGR555) than the row
holds (7 for 3bpp) is refused: nothing is imported, the command exits nonzero
and lists the tiles in donor coordinates. A tile within budget whose distinct
colors would land on one palette index (two shades sharing a nearest row
color) is collapsed and refused the same way. `--allow-color-merge` remaps
both anyway and still lists them (`over_budget_tiles`, `collapsed_tiles` with
`merged_colors`). The `remap` output field gives the overall and
per-tile color error (`--report` lists every tile with its destination Tile8);
`--remap-preview` writes donor, remapped and error panels side by side at
`--preview-scale` (default 4), with over-budget tiles outlined magenta and
other collapsed tiles orange. After `--write` the command reads the sheet back
from `--out` and reports `readback`; a failed readback removes `--out`.

## Export the room's sheets

```sh
z3ed gfx-room-export --rom /path/to/base.sfc --room 0xE6 --row 2 \
  --out-dir /path/to/new-room-bundle
```

The parent folder must exist and the output directory must be new. Each supported
slot gets its own PNG with raw indices 0–7 and the appropriate palette.
`manifest.json` identifies each file and its matching `gfx-import` palette spec.
Import an edited sheet with `gfx-import`; there is no bulk bundle import.
Repeated sheet IDs are shared data, not independent assets. Unsupported 2bpp
slots are explicitly marked and are not exported.

Existing `room-bg:<room>:<row>` explicitly selects the **left half**. The legacy
128×256 `gfx-room-export --png` and the panel's room PNG buttons apply one uniform
palette to all slots. They remain compatible with earlier indexed files but do
not represent every slot's displayed room colors. `room-slot` applies only to
single-sheet interchange; use the bundle for per-slot colors across a room.

## Decide what a dungeon tile can replace

`dungeon-tile8-catalog` traces saved room objects and known engine draws to the
physical graphics each room loads. Start with the **room and BG character** when
clicking a tile in an editor. Start with the **sheet and local Tile8 IDs** when
editing a graphics sheet. A sheet contains 64 local cells, numbered `00`–`3F` in
hex. For example, character `1EC` uses local cell `2C` in BG slot 7.

```sh
z3ed dungeon-tile8-catalog --rom "Goron Mines - Rockfall.sfc" \
  --room=099 --character=1EC --format=text
z3ed dungeon-tile8-catalog --rom "Goron Mines - Rockfall.sfc" \
  --budget=discretionary_retirement_review --format=text
z3ed dungeon-tile8-catalog --rom "Goron Mines - Rockfall.sfc" \
  --sheet=0F --tiles=29,2A,2B,2C --format=json
```

1. Read the room coverage, skipped rooms and unresolved sources. The room filter
   `--room` selects a tile to inspect across rooms sharing its backing graphics.
   `--rooms` restricts the evidence itself. The room bindings record the default
   entrance used. Pass `--project-context /path/to/project.yaze` when inspecting
   editable data whose private kit definitions live alongside the project.
2. Inspect the named owners. For a decorative retirement candidate, review
   each affected room before replacing the art. A door, rail, interactive
   statue or runtime mask can protect a tile that also appears as decoration.
   Blank pixels and zero observed references each require further evidence.
3. Inspect exact indexed artwork matches and where they are loaded. A match
   in the destination room can save a graphics allocation. Compare its palette
   and keep each object's collision, drawing and interaction behavior.
4. Check the expanded window for claimed and unclaimed sheet rows per world.
   A private kit can change its own cells while preserving shared art in another
   room. A shared replacement can serve several rooms when you intend the same
   change in all of them.

`gfx-import` and `gfx-room-import` include the exact `changed_tile8_ids` in
JSON. For each changed sheet, `dungeon_usage_argv` gives the catalog invocation
as an argument array, including the selected graphics world and project when
applicable. This lets agents inspect the original ROM before applying the edit.
Coverage excludes overworld and sprite draws, alternate entrances and
untraced runtime code.
