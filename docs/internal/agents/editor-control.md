# Native editor control without file dialogs

Start a current Yaze build with `--editor_control=true` (HTTP API build support
required). This uses the existing HTTP server, binds only `127.0.0.1` at
`--api_port` (default `8080`), disables LAN discovery, and registers only the
editor endpoint and a health endpoint. The offline CLI/ROM mutation API is not
registered in this mode. Existing `--enable_api` behavior is unchanged.

Use the repository client:

```sh
python3 scripts/yaze_editor_control.py --launch project-open /absolute/project.yaze --room 0x65
python3 scripts/yaze_editor_control.py proposal-load /absolute/proposal.json
python3 scripts/yaze_editor_control.py panel-hide dungeon.object_tile_editor
python3 scripts/yaze_editor_control.py status
```

`--launch` starts `/Applications/yaze.app/Contents/MacOS/yaze` only when Yaze is
not already running. It never closes an existing editor or launches a duplicate.
An existing process without this interface requires a deliberate restart after
preserving its work. `--executable` and `--port` support an isolated qualification
build. Legacy `--rom_file`, `--editor`, and `--room` startup flags remain usable.

Discover supported commands in `capabilities.commands` from `status`. In addition
to the navigation commands above, current builds expose `project.rom.swap`,
`overworld.stencil.apply`, `proposal.offer`, `project.save`, `project.build`,
`project.build.cancel`, and `project.run`. Send JSON to `POST /api/v1/editor/control` with
`X-Yaze-Control: 1`; requests with a browser `Origin`, nonlocal source, or bodies
over 16 KiB are rejected. Project/proposal paths must be absolute. Room IDs are
JSON integers `0..295`; the Python client also parses `0x65`.

Commands run on the main editor thread. Replies report the **actual** project,
ROM path/title/size, process/session ID, selected room, loaded proposal, unsaved
state, and visible panels. A project switch rejects any unsaved ROM, graphics,
room, palette, project settings, or raw project draft with HTTP 409. It never
saves/discards work or falls back to a file dialog for missing project ROMs.
A failed project load restores the previous context. Proposal loading is a
read-only preview; it does not apply a proposal to the ROM.

## Native workspace views

The opt-in SDL3 GPU build advertises `workspace.view.open` when native
viewports are active. Capture one successful `status` response for the project
and pass it to each command. Use `--port` on every call for an isolated editor
instance.

```sh
python3 scripts/yaze_editor_control.py status > /absolute/editor-state.json
python3 scripts/yaze_editor_control.py workspace-view-open map 0x17 --placement docked --expected-state /absolute/editor-state.json
python3 scripts/yaze_editor_control.py workspace-view-open room 0xe8 --placement detached --expected-state /absolute/editor-state.json
python3 scripts/yaze_editor_control.py workspace-view-open sheet 0x3a --placement detached --expected-state /absolute/editor-state.json
```

These commands use the active project's Overworld Canvas, Dungeon Workbench,
and Pixel Editor. Repeating a kind selects that target in the same view. Native
windows open without activation by default. Pass `--focus` to request focus.
Poll `status.state.workspace_views` for the actual placement, dock ID and
platform window ID once the editor draws a frame. The editor verifies the
retained project and ROM identity before changing a view.

On macOS, these detached views use the native title bar. With a detached view
focused, choose **Window → Dock Project View** to return it to the main editor
on the current Space. The `--placement docked` option uses the same view
placement service.

With Restore Last Session enabled, a normal quit saves the open view targets
alongside the editor's existing window geometry. Reopen the same project
with the same Yaze profile to restore them. These records live in local
app data and require no project save.

## Live Overworld Proposals (`proposal.offer`)

An agent offers Tile16 changes to the person at a running editor. The offer
only previews and changes no tile; the person decides.

```json
{"command": "proposal.offer",
 "path": "/abs/proposals/woods-trail-a/proposal.json",
 "proposal_sha256": "<sha256 of the file bytes>",
 "expected": {"pid": 0, "session_id": "", "project_path": "",
              "rom_path": "", "rom_sha256": ""}}
```

`expected` is copied from `status`; a mismatch or a changed file returns 409.
The packet (`yaze.overworld_live_proposal.v1`, at most 1024 cells):

```json
{"schema": "yaze.overworld_live_proposal.v1", "id": "woods-trail.a",
 "title": "Woods trail A", "author": "Claude", "why": "Connect woods to docks",
 "map_id": 40, "cells": [{"x": 3, "y": 7, "expected": 1, "proposed": 2}]}
```

Cells are map-local (0..31) and must change the cell (`expected` !=
`proposed`). Against the live, unsaved map each cell is
**ready** (holds `expected`), **already applied** (holds `proposed`) or a
**conflict**. The Overworld editor opens the **Proposals** panel and draws a
ghost over the real canvas (After / Before / Diff) while that panel is open.

- **Accept** writes only the ready cells into the open map as one undo step;
  conflicts are skipped. It keeps the selected map and its pin when the
  proposal's map is in the displayed world. Otherwise it selects that map,
  and says so, only when no map is pinned.
- **Reject** and **Comment** change no tile; a comment keeps it pending.
- Every decision appends to `feedback-<id>.json` beside the first offered packet
  (`yaze.overworld_live_proposal_feedback.v1`), so packets may share a folder.
  The feedback entry is written before Accept or Reject takes effect: if the
  file cannot be written (or exists but does not parse, or names another id,
  which is refused, never overwritten), nothing changes and the panel shows
  the error for a retry. History entries: `accepted`, `accept_failed`,
  `rejected`, `commented`, `undone`, `redone`, `adjusted`.
- Undo of an accepted step returns the proposal to pending (ghost shown again,
  `undone` entry); Redo accepts it again (`redone`).
- For a revision, reuse the proposal ID and the builder's `--out-dir`. The
  builder keeps each supplied `expected` tile. For a cell without one, it
  records the live tile on first offer and reuses that original across revisions.
  A cell still conflicts while the live tile differs from both original and proposed.
- In the same editor session, unchanged groups keep their decisions, undo
  tracking, comments and post-Accept adjustment records. New or revised groups
  return to review. Group and cell order may change. Read `feedback_path` in
  the offer response to follow the original comment history.
- Accepted cells are unsaved edits like any brush stroke. They reach the ROM
  file on the person's Save, **or on the next autosave when autosave is on**.
  Offer, Reject and Comment never write the ROM.

### Schema v2: groups, several maps, notes

`yaze.overworld_live_proposal.v2` labels the parts of a change so the person
can decide each part on its own. v1 packets keep loading unchanged (one
implicit group `all`); a v1 packet with `groups` or `notes` is refused.

```json
{"schema": "yaze.overworld_live_proposal.v2", "id": "dream-stream.p1",
 "title": "Dream Stream", "author": "Claude", "why": "...",
 "groups": [{"id": "trail", "label": "Trail", "why": "Walkable bank",
             "color": "#FF8800"},
            {"id": "sprites", "label": "Sprite moves"}],
 "cells": [{"map_id": 88, "group": "trail", "x": 4, "y": 4,
            "expected": 1, "proposed": 2}],
 "notes": [{"group": "sprites", "map_id": 88, "type": "actor",
            "points": [[64, 80]], "label": "Octorok"},
           {"group": "sprites", "map_id": 88, "type": "path",
            "points": [[64, 80], [128, 80]], "label": "moves east"}]}
```

- At most 4096 cells, 64 groups, 256 notes. Every cell names a declared
  `group` and a `map_id` (a top-level `map_id` is the default). A cell is
  unique per (map, x, y), so the same x/y on two maps is two cells.
- A group is one undo step, so all its cells stay in one world (LW, DW or
  special); the parser refuses a group that spans worlds. `color` is
  `#RRGGBB`; without it the panel picks one.
- Notes are drawn, never applied: no Accept writes a note, and a group with
  only notes takes Reject and Comment but not Accept. `type` is `marker`
  (1 point), `actor` (1 point: the sprite's top-left; 2 points for a move, `[from, to]`), `path` (2+ points) or
  `rect` (2 corners). Points are map pixels (-512..1023, 64 per note). A
  note without `group` belongs to the whole proposal.
- The canvas outlines and labels each group on each of its maps. The panel
  lists the groups with Accept / Reject / Comment each and a
  **Conflicts only** filter. The proposal is pending while any group with
  cells is pending, then accepted if any group was accepted.
- `requires` (optional) lists prerequisites. The only kind is
  `{"kind": "tile16_define", "ids": ["0xF2B", 3932], "defs": "defs.json"}`
  (ids are integers or `0x` hex strings, at most 256 in all). Accept of any
  group refuses with `Missing prerequisite tile16 defs: 0xF2B, ... (define
  them from defs.json first)` while a listed Tile16 is blank in the loaded
  ROM (all four Tile8 words `0x08AA`), writes no cell, keeps the group
  pending and records an `accept_failed` entry. yaze never applies `defs`;
  define the tiles first (for example with z3ed `tile16-define`), then Accept.
- `proposal.offer` also returns `maps` (sorted ROM map ids), `groups`
  (`id`, `label`, `cells`) and `notes` (count). `overworld.cells.read`
  reads one map per call (at most 1024 cells); read each map in turn.

v2 feedback adds `maps` and a `groups` object (`{"trail": "accepted"}`), and
each history entry names its `group`:

- `commented` entries carry `annotation`: a canvas-annotation draft with
  `target` (`map:0x58`), `link` (`proposal:<id>#<group>`), `map_id`, one
  `rect` shape (the group bounds in map pixels, or the 16 px cell when the
  person commented on one cell, also given as `cell`) and `note`.
  `TODO(canvas-annotations)`: the editor does not pin it on the canvas yet.
- `adjusted` entries record what the person changed after Accept: every cell
  inside the group's bounds plus one cell on each side whose tile differs
  from right after Accept, as `{map_id, x, y, before, after, in_proposal,
  proposed?}`, and `trigger`. **Done adjusting** always writes one (an empty
  list means the accepted cells were kept). Save writes one for each
  accepted group whose changed cells differ from its last entry. Undo of the
  Accept ends adjustment capture for that group.

## Character proposals in the dungeon and overworld editors

Stage a named actor with `z3ed proposal-offer --packet actor.json --project project.yaze --stage-only`. Scawful can open it from Agent Desk with **Review character** or choose the JSON file in Proposal Workbench. The same command accepts `--port` for an already authorized editor-control session. **Show in room** or **Show on map** opens the owning scene. **Before** and **After** compare the selected pose in place. **Edit Graphics** opens a detached pixel draft with the frame's palette. Placement and artwork each have their own accept and reject buttons. Use ordinary Undo in the editor that owns the accepted change and ordinary Save to publish it.

A `yaze.actor_proposal.v1` packet targets one character. For example, this moves the Happy Mask Salesman and changes one pixel on his standing frame.

```json
{
  "schema": "yaze.actor_proposal.v1",
  "id": "mask-shop-salesman",
  "name": "Happy Mask Salesman",
  "domain": "dungeon",
  "target": 287,
  "sprite_id": 232,
  "instance": 0,
  "expected": [[5, 21, 0, 0, 0]],
  "destination": [6, 21],
  "frame": {
    "asset": "mm_hms", "page": 0, "label": "Standing with backpack",
    "width": 5, "anchor_x": -3, "anchor_y": -16,
    "tiles": [0,1,2,3,-1,16,17,18,19,-1,32,33,34,35,-1,48,49,50,51,-1],
    "underlay": [-1,8,9,10,11,-1,24,25,26,27,-1,40,41,42,43,-1,56,57,58,59]
  },
  "pixels": [[6,19,9,12]]
}
```

- `expected` contains **all** live placements of this sprite type in stream order for this room or parent map and phase. Dungeon rows are `[x,y,subtype,layer,key_drop]`. Overworld rows are `[x,y,x_flags,y_flags,0]` with an optional sixth native placement ID. Use area-local 16-pixel tile coordinates. Overworld packets require `phase` from 0 through 2.
- `instance` selects a row in that list. Use `-1` to add, a null destination to remove, or the original coordinates for an art-only change. New dungeon actors accept `properties` with `subtype`, `layer` and `key_drop`. New overworld actors accept `x_flags` and `y_flags`.
- Use the project's custom artwork manifest for the asset and page. Native 3bpp frames use `"native":{"slot":4,"sheet":131,"palette":2}` in place of `asset` and `page`. The editor checks the scene's sheet assignment. A world-specific override needs its own source editor. Tile indices are page-local, in display order, with `-1` for a blank. The optional underlay sits behind the foreground.
- Each pixel is `[page_x,page_y,original_index,new_index]`. Use the same packet ID and original guards for a revision. A different scene, actor, or artwork binding needs a new ID. The review retains manual destination and brush edits across an offer. Use the shared artwork panel to see other scene references, asset names and palette users.

## Background Save, Build and Run

These commands run on the existing editor thread and call the normal session
Save, queued Build, cancellation and Run methods. They do not require a focused
window or OS input. For an isolated hidden-window worker, launch with `--service`
and `--editor_control`; follow the native isolation policy and use background
launch (`open -g` on macOS), without activation or Space focus. Do not use the
client's ordinary `--launch` as a background-launch guarantee.

On macOS, also pass `--env SDL_MAC_BACKGROUND_APP=1` to `open`. SDL2 otherwise
activates the Dock and its application during startup, even with `open -g`.
For native window checks, retain a regular app bundle with a unique executable
name so the exact-app floating/below rule can match its accessible window.

Each workflow request requires an `expected` object copied from a retained
successful status response: `pid`, `session_id`, `project_path`, `rom_path` and
`rom_sha256`. Paths are absolute and the hash is lowercase SHA-256. A stale
identity returns HTTP 409; never retry it automatically with a different identity.
The Python client currently exposes navigation and ROM swap subcommands; use its
existing `command` function for workflow requests, for example from the repo root:

```python
from scripts.yaze_editor_control import command

receipt = command(18095, {"command": "status"})
assert receipt["status"] == "ok"
expected = {key: receipt["state"][key] for key in
            ("pid", "session_id", "project_path", "rom_path", "rom_sha256")}
saved = command(18095, {"command": "project.save", "expected": expected})
assert saved["status"] == "ok", saved
```

Save uses the normal project-work-before-ROM sequence with dialogs disabled.
Untitled sprite assets refuse before any writer runs. Pending interactive saves,
write-policy refusals and incomplete saves return errors; no confirmation is
accepted automatically. Save can change the ROM hash, so explicitly obtain a new
status receipt before requesting Build.

Build queues the real configured producer. Poll read-only `status` and correlate
`state.build_attempt.attempt_id`, `session_id` and `project_path` with the response
to that Build. Its states are `running`, `success`, `failure` and `cancelled`; an
active attempt stays running until normal completion validates its output.
`build_attempt` is null when this session has no attempt. Successful results
include `output_path`, `output_sha256` and `run_eligible`. The separate
`state.workflow` object is explicitly `presentation_only`: its global UI messages
must not be used as another project's completion proof.

Run is synchronous. With an empty saved `run_script`, it returns success only
after the normal verified-output reload into the built-in emulator succeeds. When
`run_script` is configured on the **saved** project descriptor, Run executes that
launcher from the project root with the usual build child environment plus
`YAZE_PROJECT_OUTPUT` set to the absolute path of the verified build output
(quote it inside the script). Success means the launcher process exited cleanly;
YAZE does not treat that as proof the external emulator loaded the ROM or that
runtime bytes were verified. Unsaved project settings (including a changed
`run_script` buffer) block Run until Save completes, same as Build.

Generic projects admit unchanged build output after a successful configured
producer when saved inputs still match; repeat and cold-reopen builds keep that
admission without deleting prior output files. Expanded Lyra receipts keep their
existing stricter contract. A cold editor still cannot inherit another session's
build admission without its own successful build for the current saved inputs.

Example Oracle Mesen launcher (private instance; adjust profile/socket paths):

```ini
run_script=./Scripts/Mesen2/mesen2_launch_instance.sh --instance yaze-project --rom "$YAZE_PROJECT_OUTPUT" --home "$HOME/Library/Application Support/Mesen2-instances/yaze-project" --socket /tmp/mesen2-yaze-project.sock
```

A command waiting more than five seconds to begin is cancelled and cannot run
later. Once it begins, the response waits for completion. If a client itself
disconnects or reaches its longer timeout during a load, query `status` before
retrying. Do not interpret a queued request as a completed project switch.

Focused checks:

```sh
python3 -m unittest discover -s scripts/tests -p test_yaze_editor_control.py -v
# Existing unit binary after rebuilding the changed C++:
yaze_test_unit --gtest_filter='EditorControl*:EditorManagerProjectActionsTest.EditorControl*:DungeonWorkbenchContentTest.ProposalIdentityTracksSuccessfulUiAndApiLoadsOnly'
```

Native qualification should open a disposable project, select room `0x65`, load
its proposal, hide a panel, and verify the returned identity plus project/ROM
bytes. Dirty-project rejection and invalid-project rollback have focused unit
coverage; native completion is a separate gate.


### Queue work for later review

Use the project inbox when the editor may be closed or the reviewer is busy.
Queueing records a reference to a durable local packet, including its revision.
Keep its files in place so drawings, attachments and review notes can reopen.

```sh
z3ed proposal-offer --project "$PROJECT" --queue --packet "$PACKET" --author Gemini --branch "$BRANCH"
z3ed proposal-list --project "$PROJECT" --queue --waiting-only --format=json
```

The packet can be a prepared Workbench directory, dungeon overlay, overworld
proposal (v1 or v2), or actor proposal. Re-offering an identical packet keeps
its review state. Use a stable `--id` for packets without an ID.

Canonical baseline rule:

- Use the **live bundle `rom`** as the canonical baseline (`baseline_sha256` must match the active live `rom` SHA-256, never an older pre-rebase ROM or synthetic snapshot).
- Do not offer no-diff Workbench proposals where `baseline_sha256 == candidate_sha256` (pass `--allow-blank-sketchpad` only when explicitly creating an empty sketchpad for scawful).
- When the live `rom` advances, rebase stale private ROMs and Workbench packets onto the current live `rom` and re-offer cleanly.
- Attach rendered preview PNGs via `attach_proposal_previews.py` whenever proposing art, layout, or room changes.

To review a separately edited ROM, supply the live bundle `rom` baseline and the private copy:

```sh
z3ed proposal-offer --project "$PROJECT" --queue --base-rom "$BASE_ROM" --private-rom "$PRIVATE_ROM" --title "Goron Mines draft"
```

### Attach a visual preview

Workbench packets can reference PNG artwork. Overworld v2 packets can
include captioned PNG attachments. To supply a preview for any queued
proposal, pass its JSON offer receipt to the offline publisher. The first
image is the default preview. Label proposed artwork and room references
according to what each image actually shows.

```sh
z3ed proposal-offer --project "$PROJECT" --queue --packet "$PACKET" --format=json |
  python3 scripts/agents/attach_proposal_previews.py \
    --image "Proposed design" "$PROPOSED_PNG" --image "Room reference" "$REFERENCE_PNG"
```

The publisher attaches the complete set to that revision under the project's
proposal directory. Retrying the same offer and image set is safe. A new
revision can carry a new image set and the project keeps its review history.
