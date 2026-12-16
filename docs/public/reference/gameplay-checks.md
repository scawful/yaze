# Recorded gameplay checks

Use this when a static sprite preview looks right but the actor disappears,
draws a different pose or changes an earlier encounter. Yaze and z3ed inspect
the same saved observations without opening an emulator or writing a ROM.

## Run a comparison

1. Play each cartridge from a blank save, starting at registration. Retain the
   exact input tape, recording directory and no-write audit for each run.
2. Save the suite privately as `.workspace/yaze/gameplay-checks.json` inside
   the project, or keep a separate suite next to the recordings. Relative
   recording paths resolve from the JSON file's directory.
3. In the Sprite Editor open **Vanilla Sprites → Tile Selector → Spriteset
   preview → Gameplay checks**. Select **Project suite** or browse to a JSON
   file. Click **Run checks**. Select a row, a frame and a zoom level. The
   cartridge hashes are under **Details and cartridge hashes**.
4. For the same result in a terminal, run `z3ed playtest-regression
   --suite=checks.json --format=text`. The argument can also be a project
   folder or its `project.yaze` file. JSON is the default output.

A pass applies only to the pinned recordings and the specified frames. A
new build needs a new recording and a new hash. A failure means the evidence
contradicts an expectation. An incomplete result means the comparison cannot
be made, for example because the earlier inputs diverge, the source state was
never reached, or a required image is missing. Both failures and incomplete
results cause a nonzero exit by default. Use `--report-only` to inspect a
known failure without failing a shell pipeline. Invalid suite syntax still
returns an error.

## Example suite

Replace the example hashes with the SHA-256 digests from your audited runs.
Frame numbers are one-based and inclusive. JSON numbers are decimal. The
sprite slot and its hardware OAM entries have different indices.

```json
{
  "schema": "yaze.gameplay-checks.v1",
  "recordings": {
    "first": {"path":"first", "sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
    "second": {"path":"second", "sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}
  },
  "checks": [
    {
      "kind":"arrival", "name":"Guard at the bend", "run":"second",
      "room":42, "from":75825, "to":77620, "slot":2, "actor":5,
      "placement":2, "subtype":0, "return_frame":82427, "killed_mask":4,
      "pieces":[
        {"index":17, "tile":264, "palette":4, "large":true, "priority":2},
        {"index":18, "tile":292, "palette":5, "large":true, "priority":2}
      ]
    },
    {
      "kind":"pose", "name":"Rescue before recruitment", "run":"second",
      "area":118, "frame":156816, "slot":12, "actor":26, "state":2,
      "subtype":0,
      "pieces":[{"index":14, "tile":34, "palette":4, "large":true,
                 "priority":2, "dx":0, "dy":1, "hflip":false, "vflip":false}]
    },
    {
      "kind":"control", "name":"Earlier cave encounter",
      "baseline":"first", "run":"second", "room":253,
      "from":9666, "to":10699
    }
  ]
}
```

### What each check covers

* **Arrival** follows the placed actor continuously from an offscreen indoor
  load. The room, loaded sprite list, world, slot, placement, subtype and
  actor must stay consistent. If initialization consumes a placement marker,
  use `load_subtype` for the first sample in state 8. Every later sample must
  have the specified `subtype`. A paused actor must hold its world coordinates.
  The final pose must match the camera and recorded OAM. Optionally include
  both `return_frame` and `killed_mask` to compare against the same player
  and camera position with the slot clear. The mask is the numeric bit
  `1 << placement`. For example, memory bytes `04 00` mean mask 4.
  Keep `--trace-slots` running through re-entry. Return requires a settled
  sample in a different indoor room with its own loaded sprite list, in the
  same world. Without that evidence the result is incomplete. Walking back
  to the same coordinates after combat cannot prove re-entry. Inspect the
  intervening footage to establish how the player cleared the room.
* **Pose** checks a visible actor in one room or overworld area. Use `state`
  and `subtype` for actors that share a slot or change between scenes. A
  piece needs a unique OAM index, a tile including its page
  (`page * 256 + tile`), a palette and a size (`large` means 16×16).
  Optionally pin priority, both or either flip, and an exact signed `dx` and
  `dy` from the actor origin. Without offsets the piece must be within 24
  pixels on each axis. A visible origin must be within X 0–255 and Y 24–216.
  Inspect the captured pixels for palette and sheet correctness. OAM does
  not identify every writer of graphics memory.
* **Control** compares two distinct native sessions. Button states must
  match from frame 1 through the end of the window, even if the input tapes
  group held buttons differently. Every frame in the window needs player,
  camera, room, health, actor, OAM and image data. **Tick** shows a change
  in the game counter. For a message covering gameplay, the recorder must
  include the indoor flag to identify the room or area behind it. A change
  in the game counter can reveal a lost update before anything on
  screen changes. Current recordings also compare facing. Earlier recordings
  without either value can be compared to each other. Mixing the two formats
  yields an incomplete result. JSON reports first changes separately. Click the frame choices in the editor to compare each change.
  Choose an unchanged scene for this check. Deliberate artwork changes count
  as differences too.

### Compare a menu

A menu can retain the last map or room number. Name its exact module and
submodule in a `control`. For example, the recorded Save and Quit choice
stayed at module 18, step 9 for thirteen frames.

```json
{"name":"Save and Quit", "kind":"control", "baseline":"first", "run":"second",
 "module":18, "submodule":9, "from":33267, "to":33279}
```

Choose a window entirely within the named step. A different baseline step
returns incomplete. A change in the other recording fails the comparison.
The input, actor, camera, health, OAM and pixel comparisons still apply.
Use `room` or `area` for gameplay modules 7 and 9 and message module 14.
Only a control accepts a module pair. Use a timeline across menu transitions.

### Locate timing drift on a long route

For repeated runs that reach different rooms, begin with a timeline. Record
both input streams from frame 1. For example, `--capture-frames 30000,80000
--observe-frames 30000-80000` keeps two full frames plus a continuous state
trace. Use a check like this in the same `checks` array.

```json
{"kind":"timeline","name":"Where did the route change?",
 "baseline":"first","run":"second","from":30000,"to":80000}
```

A timeline crosses scene boundaries. Omit `room` and `area`. It requires
camera, health, counter, facing, actor positions and states at every frame.
It locates the first differences in those observations and the first scene
change between the two runs. It makes no comparison of screen pixels or
hardware sprites. Use the reported frames to select a short window, record
every image and OAM list in it, then run a **control** in that scene.

## Recording directory

The accepted format comes from Oracle's native-session LakeSnes observer.
Keep each session in a fresh directory. To produce a recording, run the
existing `Scripts/QA/lakesnes_gauntlet.py` under `Scripts/Agents/native_session.py
run --lane lakesnes` on a checked playable build. Use `--rom`,
`--replay-tape`, `--capture-frames` and optionally `--trace-slots`. Finish
with `native_session.py check-inputs --rom "$ROM" --no-wram-writes` on
the session input log and save stdout as `audit.txt`. Preserve the original
registration tape and the input log. Never put private ROMs or captures in
the source repository.

| File | Evidence |
| --- | --- |
| One `*.inputs.jsonl`, plus `audit.txt` | The matching frame-zero ROM load, runtime identity, successful exit and exact no-write audit. |
| `played.json` | An `oos.controller-tape.v1` array of button combinations and durations in `entries`. |
| `output.log` | A single blank 8192-byte SRAM start and the numbered frame, detail and optional state records. A sibling file named after the run with suffix `.log` is also recognized. |
| `N.png` and `N.json` | The 256×224 game frame and its OAM array. Supply all frames for control, the requested frame for pose, and the visible frame plus any return image for arrival. |
| `pad.csv` | Continuous space-separated placement samples for arrival, including any requested return. |

The reader allows 65,536 frames for a timeline and 18,000 for a visual window. Split longer
reviews at meaningful actions. Keep the full controller prefix for each part.
A successful comparison does not establish timing outside its window, prove
an earned route on its own, or replace visual review.
