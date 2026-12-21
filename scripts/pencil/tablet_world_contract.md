# World tools

Copy src/ios/iOS/TabletWorldTools.swift. Merge tablet_world_menu.patch into the first-wave canvas. The optional tablet_world_palette.patch follows it and depends on TabletPaletteBrowser. Keep the sync guards before the request and after the reply. The offline World menu opens **World tools** (globe.americas) when input and area are ready and drawing is idle. A deliberate map jump uses switchMap.

Register only bound editors in TabletWorldMenu.editors. A callback consumes TabletWorldContext and returns a view above the selection. Check the source, slot, plane, phase and bytes again in Graphics. Local Tile16 browsing and ordered Plan Art mockups need no external editor.

## Read-only inputs

The offline page and WorldArea expose playable terrain and known markers. The page base identifies a tablet project and cannot attest to a native graphics plane. Oracle/world-targets.json is an optional JSON array of TabletWorldSource objects from the paired renderer. See the Swift Codable fields and test fixture.

* project equals the offline page base. A playable override must match frame revision, tiles, parent and count. Supply its complete marker list.
* target contains kind, page, source, background, weather, key and source_sha256. The digest must bind native source bytes, aliases, graphics, profile and placement. Use exact painter keys including -background. Basic pages use playable-N-N-normal. Omit unresolved hosts, timed events and unused Minish slots.
* parent owns the physical page. world is the host sheet window. Supply phase, sheets in slot order and palette where known. Minish 192 through 207 requires its own backing.
* tiles holds 1024 local Tile16 IDs in row order. count bounds IDs. Optional atlas is base64 PNG, 128 pixels wide. Optional collision has count byte values. Collision edits are occurrence proposals. Tile32 stamps write aligned TL, TR, BL, BR cells without allocating shared entries.
* markers contain kind (entrance, exit, hole, item or warp), code, local pixel x and y, and optional arrival target. Warps require explicit destinations. Actors and scripts stay separate.

## Recovery

Yaze/WorldTools stores the snapshot and Undo and Redo history per project and surface. A changed snapshot blocks saving. Keep the previous file for recovery. There is no automatic merge or desktop export. Local ideas reference source Tile16 IDs, never Mac shelf paths.

Run quiet-build -- bash scripts/pencil/test_tablet_world_tools.sh with an optional plan-target-examples.tsv argument.
