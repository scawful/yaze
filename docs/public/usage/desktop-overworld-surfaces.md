# Desktop BG and Minish terrain

Open an Oracle Dev project and choose Overworld. Select the host on LW, DW or SW first.

* **BG** opens the assigned layout or the first populated one. IDs on the same line share both stream pointers. Changing one changes every alias on that line. Choose **BG alone**, **Above host** or **Below host** to inspect the composition. The host picker lists assigned maps and loads their actual graphics independently of ordinary map selection. Unassigned layouts use the corresponding special map for a palette preview. They leave the runtime assignment and layer order unchanged.
* **Minish** opens one of 16 independent project pages. On an unused C0, **New Shrine of Wisdom floor** seeds all 1,024 cells with Tile16 C82 and the Shrine beach (`$91`) sand sheets and palette (`5E/3B/FF/37/47/48/3E/5B`, main `00`, set `01`, anim `5B`; slot 2 uses `FF` so `W4` does not pull in Glacier Igloo `$FC`). Creating other pages starts at tile zero with the default look. Copy native page is available when the ROM supplies a row. A saved draft takes precedence.

Use **Tile16** to choose a brush or right-click a cell to sample it. Drag to paint. Each stroke is one Undo step. **Save Project** records both sets of edits in the descriptor. BG records include the source tiles and alias mask so a different source cannot silently receive them. Keep the descriptor with its ROM.

## Build a separate Oracle Dev test copy on this Mac

Ordinary Build does not compile these drafts. Save Project first. Run
`scripts/pencil/build_desktop_surfaces.command "/path/to/Project.yazeproj"`.
The command reads the Mac tool locations from the existing 911 setup, or from a shell configuration selected with `YAZE_SURFACE_PATHS`. No transfer pack is read. Review the changed BG tiles before approving the new copy.

If M1 data is present, the experimental module requires C0 with a clear landing and exit and enough stream space for every page. The script checks all 16 page identities, graphics, terrain and both nest warps. It also compares the compiled BG layouts and aliases, host assignments and all 192 ordinary maps. These checks cover ROM data only. The copy is for testing and does not replace the source project.
