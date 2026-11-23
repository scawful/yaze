# Canvas annotations

A canvas annotation is a mark the project owner draws on a dungeon room, an
overworld map or a graphics sheet, with a note such as "this area should change
to ...". Agents read the marks with z3ed, make a proposal, and reply on the
annotation. Only the owner closes one, in yaze.

Source: `src/core/canvas_annotation.h` (model, JSON, geometry, store).

## File

One file per project: `annotations.json` next to the project file
(`<bundle>.yazeproj/annotations.json` for a bundle). It is not in the ROM and
not in the project's code folder. Every edit is written at once with an atomic
replace; there is no separate Save step and the ROM is never touched.

```json
{
  "format": "yaze-canvas-annotations",
  "version": 1,
  "units": {"room": "8px tiles", "map": "map pixels", "sheet": "sheet pixels"},
  "annotations": [
    {
      "id": "ann-20261122T210405Z-1",
      "target": "room:0x25",
      "status": "open",
      "priority": "note",
      "note": "this pool should be deeper",
      "created_at": "2026-11-22T21:04:05Z",
      "rom_sha1": "3981ea7b...",
      "shapes": [{"type": "ellipse", "points": [[10, 12], [22.5, 30]]}],
      "replies": [
        {"author": "Codex", "created_at": "2026-11-22T22:00:00Z",
         "text": "Proposal ready", "link": "handoffs/pool/proposal.json"}
      ]
    }
  ]
}
```

| Field | Values |
|---|---|
| `target` | `room:<id>` (0-0x127), `map:<id>` (0-0xBF), `sheet:<id>` |
| `status` | `open`, `addressed`, `closed` |
| `priority` | `note`, `bug`, `blocker` |
| `rom_sha1` | SHA-1 of the project ROM when the mark was drawn |
| `link` | Optional. What the mark belongs to, for example `proposal:<id>#<group>`. Free text, stored unchanged, omitted when empty |
| `replies[].link` | Optional. What a reply points at: a proposal file, commit or URL |

Shapes use game units, never screen pixels: 8px room tiles (0-64, fractions
allowed) for rooms, map pixels (0-512) for maps, sheet pixels for sheets.

| `type` | `points` | Meaning |
|---|---|---|
| `rect` | 2 opposite corners | The area inside |
| `ellipse` | 2 corners of its bounding box | The area inside the ellipse |
| `path` | 2 or more | A freehand stroke. A stroke whose ends nearly meet counts as the area it circles |
| `arrow` | tail, head | The spot under the head |
| `marker` | 1 | A pin on one spot |

An annotation with no shapes is a note on the whole room, map or sheet. Notes
imported from the older `Docs/Dev/Planning/annotations.json` are of this kind;
that file is read once per entry and never changed.

An annotation is a comment. It is never an edit: no yaze or z3ed command
applies one to a room, map or sheet, and the file has its own `format`, so it
cannot be loaded as a `yaze-dungeon-proposal-overlay` document. Fields may be
added in version 1; existing fields keep their names and meaning. A reader
ignores a field it does not know, and a writer that does not know a field
drops it on the next save.

A file with an unknown `format` or `version`, or with invalid entries, is
reported and left as it is. yaze and z3ed do not overwrite it.

## Agent workflow

```bash
z3ed annotation-list --project-context=<project.yaze> --status=open --format=json
z3ed annotation-list --project-context=<project.yaze> --rom=<rom> --target=room:0x25 --format=json
z3ed dungeon-render --rom=<rom> --room=0x25 --overlays=annotations \
  --annotations=<annotations.json> --output=room25.png
z3ed annotation-reply --project-context=<project.yaze> --id=<id> \
  --text="Proposal ready" --status=addressed --link=<proposal or commit>
```

1. List the open annotations. Each map annotation reports the Tile16 cells it
   covers (`tile16_cells`, cell = 16 map pixels). With `--rom`, each room
   annotation also reports the objects and sprites whose footprint the shapes
   touch (`objects_under`, `sprites_under`); without a ROM it is still listed
   with `contents_available` false.
2. Compare `rom_sha1` with the ROM being read. When they differ the room has
   changed since the mark was drawn; say so in the reply.
3. Make the proposal. Do not edit the mark.
4. Reply with `--status=addressed` and a link. `closed` is refused for agents,
   and an agent cannot change the status of a closed annotation.

`--annotations=<file>` names the file directly when no project file is at hand.
`dungeon-render --overlays=annotations` draws every annotation on the room
that is not closed and takes the same two arguments.

A map annotation stays inside one 512x512 map. Its `map:<id>` is the grid cell
the mark was drawn on, not the parent of a large area, so a mark on the
lower-right quarter of a large area names that quarter's own map id.
