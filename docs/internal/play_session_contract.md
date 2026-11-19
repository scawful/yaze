# Play session contract (`oos.play_feedback.v1`)

Shared jump list and in-play notes for yaze Review Boards, desktop Mesen2-OOS,
and Retroid Android Mesen2-OOS. The story tables stay in the Oracle checkout.
This contract does not add a second copy of those tables.

## Inputs

| File | Schema | Who applies it |
|---|---|---|
| `Data/debug/checkpoints.json` | `oracle-debug-checkpoints/1` | Desktop Cheats (`OracleCheats`) and Android Progress |
| `Data/debug/warps.json` | `oracle-debug-warps/1` | Desktop Cheats and Android Warps |
| `Data/debug/save_state_library.json` | entries array (no separate schema) | Savestate file load on every surface |

`library_root` defaults to `Roms/SaveStates/library` when the file omits it.

A savestate entry uses `state_path` when present, otherwise `path`. A bare
filename is joined to `library_root`. A relative path is joined to the Oracle
project root. Absolute paths are kept. Any `..` segment is dropped from the
catalog. The label is `label`, then `meta.label`, then `description`, then `id`.

Checkpoint and warp rows are parsed by yaze `PlayCatalog`
(`checkpoint`, `warp-entrance`, `warp-area`), including the `after` chain and
the WRAM pokes a jump would write. Warp rows come from `entrances` and
`areas`. Savestate catalog ids are `savestate:<id>`. Desktop and Android use
`warp-entrance` and `warp-area` for the same rows.

## In-play feedback

All three surfaces append to:

`<review-boards>/in-play/feedback-in-play.json`

The file is `yaze.review_board_feedback.v2` with board id `in-play`, so
`Scripts/Review/collect_feedback.py --dest <review-boards>` already collects it.
`play_schema` is `oos.play_feedback.v1`. Each history row may include:

```json
"play": {
  "source": "yaze",
  "savestate": "Roms/SaveStates/library/example.mss",
  "jump": {"kind": "savestate", "id": "pre_d6", "label": "D6 gate"}
}
```

`source` is `yaze`, `mesen-desktop`, or `mesen-android`. `jump.kind` is
`checkpoint`, `warp-entrance`, `warp-area`, or `savestate`. Yaze Review Boards
read and write this same `play` object.

Decisions are `comment`, `needs_changes`, and `looks_good`. Categories are
`bug`, `review`, `general`, and `layout`. A bug logged while playing uses
`needs_changes` and category `bug`. A review note uses `comment` and category
`review`.

Review-boards directory:

1. `OOS_REVIEW_BOARDS`, `YAZE_REVIEW_BOARDS`, `OOS_REVIEW_BOARDS_DIR`, or
   `YAZE_REVIEW_BOARDS_DIR`
2. Yaze's app-data `review_boards` when the note is written from the state
   library, and the open board's own folder when it is written from Review
   Boards
3. Desktop Mesen2-OOS otherwise uses the save-state library folder
   `review_boards/`
4. Android bug snapshots append `<captures>/BugReports/in-play/feedback-in-play.json`

Writers create `in-play/` on submit. They do not write a `.yazeproj` bundle
unless that path is the running yaze app-data directory. Collection from
Android is `adb pull` of the captures `BugReports` folder, then
`collect_feedback.py --dest` on that copy.

## Savestate load

- Yaze sends socket `LOADSTATE` with `path`, `pause=true`, and
  `allow_external=true`.
- Desktop calls `EmuApi.LoadStateFile` on the resolved file.
- Android calls `MesenNative.loadStateFile` when the file exists under
  external files `OracleLibrary/` plus the project-relative `state_path`.

Yaze lists checkpoints and warps and can attach them to a note. Desktop
`OraclePlayJump` writes the catalog's story bytes and warp pokes, then copies
the save block into the active SRAM slot. Android Progress and Warps apply the
same JSON through the existing checkpoint and warp actions.
