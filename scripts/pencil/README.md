# Yaze on iPhone and iPad

Home opens directly. Tap a room, sheet or character to continue working,
or tap a section title to browse its library. Search by name or hex ID.
Pull down to refresh the project index. The room entrance and graphics
window stay with each preview. Local art appears on the shelf. A saved
layout opens in **Build room**.

**ImGui** in the header opens the ROM-backed editors. Open a ROM or a
portable project under **Projects**. For Oracle use the project bundle
with its graphics, manifest and bound ROM. The editor picker switches
between Dungeon, Graphics and the other ImGui editors. **Home** leaves
the loaded editor in memory while you work with mobile documents.
The project library and ImGui each keep their own changes.

## Draw without a project

On a clean install, draw on the 16 × 16 canvas on Home. Choose an ink
and drag to draw. Ink zero erases. Undo and redo work directly on Home.
**Edit full sheet** copies the sketch into the first frame of an indexed
drawing. The sketch remains available until you clear it.

Use **New drawing** to start a blank sheet. Change the nontransparent
inks in the inspector. **Save** writes to this device. Tap the drawing
under **My drawings** to reopen it.

**Import PNG** keeps palette indices, including repeated colors. Choose a
noninterlaced 1, 2, 4 or 8 bit indexed PNG using indices 0–15. Images up
to 128 × 32 sit at the top left of one page. A 128-wide pack can hold
two or three stacked pages, 64 or 96 pixels high. Packs with a standard
eight-row palette strip are 40, 72 or 104 pixels high. If the file has
transparency, only ink zero may be transparent. Export all pages together
with or without the strip. The original file stays separate.

## Pair a saved project

1. Start the updated WorldSync helper for the project on a trusted local
   network. Its private folder must already contain the bound project,
   Mac.json, world-link.json and original page 97. The existing private
   World.json installation still works.
2. On the Mac, open **Pair Yaze.command** in the release folder. For a
   custom location, set `YAZE_PENCIL_HOME` before running it. Keep the code
   private. Closing the window cancels the invitation.
3. On Home choose **Mac → Pair project**. Scan the invitation,
   check the Mac name and confirm. The code is valid for one use within
   two minutes. A different project cannot replace an existing binding.
4. Return to Home. The first connection downloads the project index.
   Open a document to cache it, or use **Select → Download** for a batch.
   **Downloaded only** lists items available offline. Pausing **Sync** keeps
   downloaded artwork and local drafts available. The full offline
   Overworld still requires the separately installed map data.

In a room or a global graphics sheet, open **Mac & Sync**. With the same
saved project open in desktop Yaze, **Check desktop session** verifies the
project, revision and running session. **Show … on Mac** selects the room
or sheet there. Only default room views and global sheets are supported.
The helper refuses a changed session or a mismatched save. This action
leaves unsaved edits in place and never requests Save or Build.

To go the other direction, choose **Mac & Sync** on Home, then **Check
desktop session**. Under **Open from Mac**, tap a room or sheet. Yaze
checks the session again and opens that saved document with any drafts
on this device. Unsaved desktop changes stay on the Mac.

**Connect desktop previews** uses the separate desktop API connection
and its own pairing code. The room viewer, sheet preview and commands
depend on that connection. **Live Pencil & Overworld** uses the separate
Mac Remote service described below. Neither service is required to draw
locally or send a project review.

## Work on the canvas

- Pinch to zoom and use two fingers to pan. In **Pan**, drag one finger
  or double-tap to zoom and fit. The focus button hides the inspector.
  Rotate the device for a side-by-side layout. On small screens the
  sliders button switches between drawing tools and canvas controls.
- Choose **Dungeon** and open a room. Tap a piece, tap again to cycle
  overlaps, then choose **Paint object** or **Edit this sheet** from its
  artwork. **Build room** opens construction. Drag a verified piece,
  adjust its position, duplicate it or save a group as a stamp. **Original**
  shows the saved room, including pieces that cannot be reconstructed.
- In **Graphics**, draw, erase, sample an ink, fill, make a straight line,
  or select a rectangle. Copy, paste, flip or rotate a square selection.
  The sheet and frame editor share history. The eye compares against the
  source or last saved local drawing. On iPad enable Pencil-only drawing
  for one-finger panning. A Pencil double-tap switches the eraser.
- In **Frame**, choose 8 × 8, 16 × 16, 16 × 24 or 32 × 32. To use a
  custom size, select a rectangle and choose **Use selection as frame
  size**. Tap thumbnails to edit frames,
  set the start and end of a loop, adjust playback speed or enable onion
  skinning. Pause playback to paint. **Sprites** opens project poses or
  indexed artwork when available. Pose edits follow the source tiles,
  including mirrored and repeated uses. Unverified poses stay read-only.
  Each piece uses its own OBJ palette row. With a room selected, the
  palette comes from that room. Other poses use the saved world colors
  when known, with desktop preview defaults for unplaced sprites and
  area-dependent inks. An index preview means the palette is unavailable.
  In sheet view, tiles shared across rows follow the current frame.
  Unassigned or ambiguous tiles keep the sheet preview colors.
  If the directory lists candidate source sheets, choose a sheet to edit
  it directly. This leaves the character’s sheet assignment intact.
- **Shared draft** changes local uses of the same verified source.
  Variation A, Variation B and Scratch are separate drawings. A protected
  source opens in preview until you choose a variation. A sprite review
  sends an indexed PNG and its palette to the Mac. Open **View → Proposals
  → iPad** in desktop Yaze. Check the image and choose **Copy to Scratch**.
  Each 128 × 32 page becomes a separate 4bpp drawing. One undo removes
  the whole import. Scratch uses SNES palette precision. The full indexed
  PNG remains in the helper’s private sync/sprite-review directory.
- Use **Undo**, **Redo** and **Save**, or Command-Z, Shift-Command-Z and
  Command-S with a keyboard. Each stroke counts as one edit. Back offers
  inline options when leaving a changed document. Local saves and Mac
  review submissions are separate actions.

## Live Pencil setup

Run the helper on the same Mac as Yaze, on a trusted LAN. Its dependencies
are Python 3, Pillow and cryptography. Set YAZE_PENCIL_HOME to a private
directory outside the checkout for each pairing. The default is
~/Library/Application Support/Yaze/Pencil.

1. Run `python3 scripts/pencil/pair.py <Mac-LAN-IPv4>` once. The certificate
   lasts seven days. Keep the private key on the Mac. Treat Mac.json as a
   secret and transfer it privately over USB to the main app's data container
   in Library/Application Support/YazePencil/Mac.json. Never put these files
   in Documents, an app bundle, a project or version control.
2. Start `python3 scripts/pencil/serve.py` for a four-hour session. Quit
   with Control-C. The bridge listens on the specified interface on port
   49718 and uses Yaze's loopback editor control at 127.0.0.1 port 8080.
   Leave the desktop editor control on loopback. Live painting does not
   require screen capture, a ROM copy or changing the TV output.
3. On the Mac, focus Overworld and show Unified Light and Special only.
   In the window menu beside View choose **Overworld → Enable Live Pencil
   (1 hour)**. **Stop Live Pencil** revokes editing. Join from the iPad.
4. The opening Pencil mode is Pan. Fingers pan and pinch. Sample picks
   one Tile16. Select copies a rectangle inside the active map. Choose
   Brush to stamp it with the top left at the tip. Tap a neighboring
   map with a finger to select it. Only the active map is live. Neighbor
   previews require matching saved 512px images in World4/<decimal ID>.png
   in the private iPad directory. Refresh these from the correct project.
5. Tap Tile16 to search, filter, choose an existing ID or compose a
   New Tile16 draft. Draft recipes stay on the device. The Mac must
   independently verify buffer, usage, page and overlay references before
   allocation. No free ID is inferred from what appears on one map.

The optional separate map proposal workflow requires a private saved
snapshot.json (editor status), base.sfc and art/world.yaze from the same
project on the Mac. Without these inputs the bridge only serves project
status and live operations. Drafts never apply automatically.

## Local checks

Run `python3 scripts/pencil/test_project.py`,
`python3 scripts/pencil/test_live.py` and `scripts/pencil/test_canvas.sh`.
None connects to the editor. Device testing still needs a paired iPad and
a disposable map for paint and undo.

## Offline project editing

The main app opens each project editor full screen.
Mac Remote is optional. Existing app support data supplies the local page
and artwork. Local drafts remain in Application Support/Yaze/Overworld,
separate from the paired artwork and from the Mac document.

The optional world_host.py login job uses its own private YAZE_PENCIL_HOME,
local DNS name, TLS identity and port 49719. World.json on the device is
a private pairing file. Never put that file, a key, or project data in Git.
The job serves authenticated POST requests at `/v1/<page>/world` and
one-use, empty POST requests at `/v1/97/studio-pair`. It needs a project binding,
the local decoder, the original page metadata, a private project context
template and installed z3ed. It checks the saved ROM and reads a private copy.
The tablet receives page cells, derived art, native area membership, entity markers and selected map properties. Offline terrain changes stage
as the current proposal under sync/<page>/review/terrain.json. A successful
sync after Undo replaces or withdraws that proposal and archives previous
terrain packets in sync/<page>/history. Other review types stay separate.
These proposals never write the project.
Both sides retain conflicting edits. Tile graphics changes with outstanding
local edits require review. Switching off sync in the canvas keeps edits local.

Run python3 scripts/pencil/test_world_sync.py for offline merge and replay tests.

### Dungeon and Graphics review

Open Dungeon or Graphics directly from Home. Save the construction draft or
the standalone sheet on iPad, then choose **Send to Mac for review** with
Sync enabled. For a protected sheet, **Edit Variation A** opens a separate
drawing. A study stays separate from the source even after sending.
**Mac & Sync** lists delivery receipts.

For a sprite with an indexed artwork file, **Edit artwork** opens a
separate drawing. Save it and send the drawing for review. The helper
checks the saved project, sprite, subtype, source indices and palette.
It stores `editable.png` and `review.json` in
`sync/sprite-review/<receipt>/`. Review the image in **View →
Proposals → iPad** and choose **Copy to Scratch** to work on an independent
copy. Retrying the same
drawing returns the original receipt. The helper leaves the source PNG
untouched.

On the paired Mac, open the same saved project and choose **View → Proposals → iPad**.
Use the arrows to review each submission, newest first. **Apply** adds
terrain or room objects to the desktop draft. Undo and Redo work in the
corresponding editor. Save normally, then Build. Existing edits to the
same objects or cells may require a new sync. Refresh reads the latest
packet without changing the draft.

For a variation, **Copy to Scratch** stores a separate Graphics drawing
immediately. Sending the same snapshot again leaves that drawing intact.
The original sheet stays unchanged. Shared pixels can only be applied
with helper clearance, a matching window, matching pixels and a project
policy that permits shared-sheet reviews. A project with `write_policy=block`
supports detached studies.

Both sides need the updated app and helper. The receipt identifies a folder
inside the pairing directory at `sync/editor-review/<receipt>/`. Open
`preview.png` for the saved sheet above the drawing in grayscale, or the
saved room with old origins in red and proposed origins in cyan. The
placement diagram does not render changed object extents. The accompanying
`review.json` retains the revision, source and proposed data. Each deliberate
send creates a snapshot. Retrying identical content returns the same receipt.
The Mac helper does not apply these snapshots to the game or desktop editor.

### Area editing

The mint outline and Fit use the parent and size records for all 192 pages.
A dashed line bounds the editable page inside a multi-page area. Tap a
neighbor to switch pages. Sync refreshes saved siblings once per Mac
revision. The Mac file time describes the saved terrain file. In-flight
desktop changes are invisible until saved.

In Pan, tap a marker for overlapping records. Entities filters by kind and
sprite phase. Choose a row to locate its page and cell. Items, entrances, holes and
exits are read only. Select a rectangle and open Terrain stamps to keep a named brush
on the tablet. Reuse requires matching atlas data. Brush and Tile controls
offer a four-connected Fill with one undo step.

### Map properties

The inspector reads overworld-describe-map and resolves child ownership
with the native area property command. The Objective-C++ bridge calls
BuildOverworldMetadataPasteEdits for palette and graphics transfers.
Only exposed fields participate. The tablet keeps proposals in Properties
beside the page drafts. Closing without queuing discards panel changes.
The helper runs overworld-set-area-properties without --write on private
inputs. It checks the expected values, native reload and unchanged file
before recording a review under sync/<page>/properties. These packets
are separate from tile proposals. There is no automatic apply or Mac
review UI for property packets. Removing a local draft keeps earlier
Mac review files. A different project revision requires fresh review.

After updating both clients, refresh an area before taking it offline.
Older helpers still support terrain. No new pairing is needed.

### Sprite proposals

In Entities, choose Add sprite or Edit on a sprite row. Search the ID list
by name or hex code. Project labels take priority over names from the native
sprite list. Unnamed slots retain their numeric IDs. Tap or drag on the
area preview, or use the column and row controls for exact placement.
The mint square marks the proposal, orange marks the source, and indigo
marks other saved sprites in the same phase. A replacement keeps its row
and phase. Propose removal targets the selected row.

Queue draft saves the proposal locally. Each draft is checked independently
against the saved Mac revision. The helper reuses the native add, move and
remove sprite commands in dry-run mode. It compares the complete before
and after lists and checks the original ID, phase, row and position.
Review packets stay in sync/<parent>/sprites. A revision change requires a
new proposal from the latest saved record. Swipe a draft to discard its
local copy. Previously staged proposals stay on the Mac. An independently
validated set of proposals still needs combined review before application.

### Open Oracle project library

Home links directly to Dungeon, Graphics and Sprites. The paired
helper supplies a searchable index of saved dungeon headers and graphics
sheets. The index refreshes with the saved project revision. Previews are
fetched when opened and cached locally. Use **Downloaded only** to find
previously viewed rooms and sheets in the current revision and window.
An uncached preview needs a connection. The library never sends raw ROM
bytes, project files, export paths or native diagnostic logs.

Dungeon uses the native room renderer. The entrance picker requests a new
render for that entrance. Tap within a traced piece, repeat to cycle stacked
objects or use the arrows for other occurrences of the selected type.
A room with no verified trace falls back to origin markers. Expanded room
headers may exist without a layout. A sheet number in a room is a reference
and does not establish the graphics window or its palette.

Graphics opens a global or explicitly windowed sheet. Select Light, Dark,
Special, Dungeon or Minish for windowed sheets. Only verified indexed data opens
for pixel editing. The cached image alone supports inspection.
The separate ROM-backed workspace still uses native tool selection.
The graphics sheet inventory is distinct from detached art catalogs.

Run the following focused checks from the Yaze tree.

    python3 -B scripts/pencil/test_world_sync.py
    quiet-build bash scripts/pencil/test_tablet_browser.sh
    quiet-build bash scripts/pencil/test_room_picking.sh
    quiet-build bash scripts/pencil/test_tablet_library.sh
    quiet-build bash scripts/pencil/test_canvas.sh

### Mobile editor qualification

Run `bash scripts/dev/check-editor-workflows.sh tablet "$PWD"` from the Yaze
root. The indexed drawing, gesture math, sprite mapping and link controls
also run independently.

    quiet-build -- bash scripts/pencil/test_studio_pixels.sh
    quiet-build -- bash scripts/pencil/test_studio_png.sh
    quiet-build -- python3 -B scripts/pencil/test_studio_link.py

For UI tests use a Mac with Xcode, XcodeGen, Pillow, an installed iOS
Simulator runtime and the matching `ios-sim-debug` native bundle. Follow
the normal build lane and run preflight before building. Generate the
project from `src/ios/project.yml`. Use a separate simulator identifier so
these tests cannot run against the regular app.

    scripts/agent_build.sh --preset ios-sim-debug --preflight yaze_ios_bundle
    scripts/agent_build.sh --preset ios-sim-debug yaze_ios_bundle
    (cd src/ios && xcodegen generate)
    derived="$PWD/build/StudioTests"
    quiet-build -- xcodebuild -project src/ios/yaze_ios.xcodeproj \
      -scheme YazeStudioUITests -configuration Debug -derivedDataPath "$derived" \
      -destination 'generic/platform=iOS Simulator' ARCHS=arm64 CODE_SIGNING_ALLOWED=NO \
      YAZE_IOS_BUNDLE_ID=org.halext.yaze-ios.studio-test build-for-testing
    quiet-build -- bash scripts/pencil/test_studio_ui.sh "$derived" iPhone-SE-3rd-generation unpaired
    quiet-build -- bash scripts/pencil/test_studio_ui.sh "$derived" iPhone-SE-3rd-generation
    quiet-build -- bash scripts/pencil/test_studio_ui.sh "$derived" iPad-Pro-11-inch-M4-8GB

Each run creates and removes its own simulator, checks persisted files and
keeps screenshots and the result bundle under the printed report directory.
For a ROM-backed ImGui check, set YAZE_STUDIO_FIXTURE to a disposable
ROM or self-contained .yazeproj with relative paths, then run the same
script with the final argument imgui. It checks both editor selections,
returns through Home and compares the sandbox files against the originals.
For a private sprite color check use the final argument poses with
YAZE_STUDIO_FIXTURE set to a versioned library folder containing the
roster and global sheet and spriteArt packets for $8A and $8D. The test
checks that $0E keeps its palette when switching to Sheet and that $EF
changes rows on frame eight. It compares the ink values from the
accessibility tree with the source and saves screenshots for visual review.
No game data belongs in Git.

Use `test_studio_pair.sh <disposable-simulator-UDID>` with a booted, private
simulator to exercise QR decoding and pinned TLS on loopback. Its optional
second and third arguments are a test Mac Yaze executable and a disposable
fixture ROM. This also checks desktop selection and sprite PNG delivery.
Actual camera scanning, Pencil input, Wi-Fi, desktop window focus and
review acceptance through Save, reopen and Build require separate checks.

### Dungeon object artwork

With a paired project and an object trace from the room renderer, open a room,
choose an occurrence and open its full object. Pick a tile to see its sheet and
palette row. Paint changes every visible use of that source pixel in the object,
including flips. Save stores the edited indexed sheets on this iPad for that
project revision. Where Used checks downloaded room drawings and can request
missing default views. A tile may be covered by later objects in the final room.

Planning saves an image and a proposed room position separately. Staging sends
saved tile differences from the selected object for review. The Mac helper
rerenders the source and checks its pixel digest before writing review.json
and indexed PNGs under sync/object-art in its private store. **View →
Proposals → iPad** shows the saved sources on the left and the edited sheets
on the right. Check the entrance and object number. **Copy to Scratch**
creates detached drawings with the original indices. Tiles edited in both
palette halves produce two palette views of the same indices. An import dry run
can flag reserved or unsupported sheets. Recheck the current source and preview
in native Yaze before any separately authorized import or project save.

### iPad map surfaces

BG and Map → Minish use the same pan, pinch and Pencil grid as the overworld. Fit shows the full 4×2 or 4×4 canvas. Tap a page with a finger to activate it. Shared overlay IDs edit one document. Above and Below blend the selected background with a host map at 65% upper-layer opacity for placement. This preview does not simulate SNES priority or change a host assignment. New C0 drafts start on a 32×32 C82 floor with the Shrine of Wisdom nest appearance. Existing drafts keep their tiles and history. C1 through CF and older packs use Special 93. Neither editor writes the paired ROM. Switching snapshots preserves previous drafts in Application Support under Yaze/SurfaceDrafts.

For a paired build, supply the isolated Mac helper runtime (the directory containing runtime.py) and its WorldSync directory. Run from the checkout root before compiling the iOS asset catalog.

```sh
python3 -I -B scripts/pencil/tablet_surface_pack.py --runtime "$YAZE_PAIRED_RUNTIME" \
  --workspace "$HOME/Library/Application Support/Yaze/WorldSync" \
  --output src/ios/Media.xcassets/WorldSurfaces.dataset
bash scripts/pencil/test_surface_drafts.sh
```

Only the export code belongs in source control. The generated dataset contains project-specific art. Without it the extra canvas reports a missing snapshot. The helper release supplies check_tile16_pins and the native renderer. Use a saved project with authored OOSV v1 tables. Re-export after changing the dictionary or the host graphics.

For the native shape contract test, set YAZE_PENCIL_RENDERER_SOURCE to the matching renderer checkout when it differs from the app checkout. It must include the layout lint and diagonal donor tests.

### Save directly over the paired connection

Use **Save to Mac** on a painted page. The paired helper needs tablet_surface_sync.py, tablet_surface_import.py, tablet_surface_pack.py and the same surfaces.json alongside world_sync.py. Include all four in the runtime manifest. The request only uses the existing paired world endpoint. It binds the project, version, host, source, aliases, atlas and previous save revision. No path or build command comes from the tablet.

The helper saves into project/iPad-Surfaces under the exact saved snapshot. For Minish, it also commits the M1 page into project.yaze when it can acquire the editor lock. A descriptor change requires a normal Mac Save to refresh the native receipt. An open editor keeps ownership. If the tablet reports a Mac project draft, tap Save to Mac again after closing the editor to commit that Minish page. Backgrounds remain project drafts pending layout approval. Existing game hooks and the live ROM are untouched.

Double-click import_surfaces.command to review and build from all paired drafts without selecting files. The launcher uses --paired and creates an isolated review project. Minish is project data only until the runtime provides native map slots. Run python3 -B scripts/pencil/test_surface_sync.py for lock and replay controls.

### Optional file export

Choose **BG**, or **Map → Minish**, paint, then use the share icon to share the JSON via AirDrop or Files. Select all pages to combine in a single import. The Mac uses the matching exported surfaces.json, a trusted paired decoder directory and the saved Dev project. The transfer contains no project paths or commands.

```sh
python3 -E -s -B scripts/pencil/tablet_surface_import.py \
  --project "$YAZE_PROJECT_BUNDLE" --pack "$YAZE_SURFACE_PACK" \
  --decoder "$YAZE_PAIRED_RUNTIME/bin" --review \
  --output "$HOME/Zelda/Projects/iPad Review.yazeproj" "$HOME/Downloads/Yaze-96.json"
```

For Finder, copy import_surfaces.command, tablet_surface_import.py, tablet_surface_pack.py and surfaces.json together into a private directory outside Git. Configure surface_paths.zsh there with absolute paths for project, decoder, python, ASAR_BIN and MESEN2_OOS_ROOT. The launcher uses the installed quiet-build and the project's Dev build script. It reveals the review copy in Finder and prompts before building.

The importer rejects stale descriptors, ROMs, atlas identities, repeated pages and alias mismatches. The Map32 writer reserves ordinary and overlay references before taking blank definitions, refreshes native checksums and compares all 192 playable maps. Review the affected IDs before approving the new copy's terrain fingerprints. The compiler still checks the approved layouts. The original project, running Yaze session, helper and drafts remain unchanged. This copy omits backups, symlinks, run artifacts and session history. It has no native Save receipt. Open it in a compatible Yaze and Save before promotion.

Minish stores authored M1 records in project.yaze with default appearance settings. The C0 renderer uses the matching light-world 00 graphics and palettes. The 911 atlas remains part of the draft key for compatibility. This does not allocate game maps or activate Minish gameplay. Existing authored slots are protected. The release has to be refreshed after project changes.

Run `python3 -B scripts/pencil/test_surface_import.py` for offline format checks. Device sharing and the compiled ROM need separate verification.

### Experimental Shrine nest build on Mac

Install build_minish_nest.command and tablet_minish_build.py beside the paired
importer. In surface_paths.zsh set oracle to a local Oracle checkout containing
the exact BASE and MODULE revisions in tablet_minish_build.py. The module is a
separate Oracle development dependency. No ROM or module is distributed here.

Choose 2 for a fresh blank C0 with walkable Tile16 C82. For an authored
version, paint Minish C0 on iPad, use Save to Mac, then choose 1. Keep
columns 15–16 clear on rows 16–17 and 29–30 (zero-based). The prototype
shares 192 compressed bytes across C0–CF. Exceeding this limit stops the
build and leaves saved pages intact. Only C0 has an entrance.

Each run creates a new test project next to the original, builds with
--enable minish_module_1c and verifies the compiled rows and warp records.
Rebuild from the launcher after edits. The route enters from the west-bank
root on Shrine beach (91) while small and exits south onto the sand.
Build 911 still uses substitute graphics. Regenerate WorldSurfaces with tablet_surface_pack.py for the updated editor. ROM readback cannot verify
appearance, traversal or camera movement in game.
