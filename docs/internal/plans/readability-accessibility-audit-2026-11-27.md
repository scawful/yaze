# Readability and Accessibility Audit — 2026-11-27

Scope: fonts and text size, theme contrast, icons, keyboard focus, and the
features Dear ImGui 1.93 does not provide that yaze must build itself.
Base: `master` at `1ecf89f9b`. Related: F-09 "DPI and font roles" in
`imgui-1.93-upgrade-2026-10-26.md`, rule list in `editor-ux-audit-2026-10-31.md`.

Evidence method: code reads and greps, plus a WCAG contrast script run over
`assets/themes/*.theme`. Nothing in this audit was checked visually in a
running yaze window.

## Status (2026-12-06)

| Item | State |
|---|---|
| R1 mono role | Done: `gui::GetMonoFont()` (`font_roles.h`) in text, hex and disassembly views |
| R2/R3 contrast | Done at 3:1: `ApplySmartDefaults` lifts `text_disabled` and error/warning/success/info against the window (`8b8337f53`); 13 presets change, Classic YAZE does not. A 4.5:1 status floor would also shift Classic error (4.3) and success (3.9), so it was not taken. `TextMuted` migration not started. |
| R5 tooltips | Done outside owner-gated areas (`8b8337f53`). Still open: `overworld/` (scratch_space, overworld_editor), `settings_panel.cc` close, `dungeon_workbench_room_inspector.cc` bulk nudge/size (8) |
| R6 atlas indices | Done (`0211bdbe3`): dashboard and editor-picker cards draw icons with the current font |
| Zoom shortcuts (§4.3) | Already present: `ui.font_scale_*` (Ctrl/Cmd `=` `-` `0`) |
| R4, R7, R8, R9 | Open |

## 1. What yaze already has

Do not rebuild these.

| Control | Where | Mechanism |
|---|---|---|
| Text size presets (Small 0.9 … Largest 1.5) + 0.5–2.0 slider | `settings_panel.cc:1347-1372` | `style.FontScaleMain` |
| Interface scale 75–200 % (text + spacing + controls) | `settings_panel.cc:1316-1331`, `theme_manager.h:364` | `style.FontScaleDpi` |
| Bundled font picker (5 faces) | `settings_panel.cc:1066-1075` | `SetActiveFontIndex` |
| Installed system font picker | `settings_panel.cc:1207-1280` | `LoadInstalledFont` |
| Reduced motion | `user_settings.h:78`, `animator.h:77` | animator profile |
| Keyboard navigation | all window backends | `ImGuiConfigFlags_NavEnableKeyboard` |
| Dynamic font sizes | ImGui 1.93 | `PushFont(font, size)` without atlas rebuild |

Bundled faces (`font_loader.cc:24-29`): Karla Regular (default, index 0),
Roboto Medium, Cousine Regular (monospace), IBM Plex Sans JP Bold, Droid Sans.
Every face gets Material Icons (2,183 glyphs) and Noto Sans JP merged in.

## 2. Findings, ranked

### R1. Code and hex views render in the proportional UI font

- `gui/widgets/text_editor.cc:812`, `:854` and `gui/imgui_memory_editor.h:321`,
  `:342` measure one glyph and assume every glyph has that width.
- No `PushFont`/`FontScope` call exists under `src/app/editor/code/` or
  `src/app/emu/debug/`, so the assembly editor, project file editor, hex
  editor and disassembly use Karla (proportional).
- Effect: cursor position and hex columns drift from the drawn glyphs on
  lines with narrow or wide characters.
- Fix: a monospace text role (see §4) pushed by these views. Cousine is
  already loaded.

### R2. Hint text uses the disabled-text color, and that color is too dim

- `src/app` has 1,179 `ImGui::TextDisabled` calls. Most are hints, empty
  states and secondary labels, not disabled controls. Disabled widgets use
  `style.DisabledAlpha`, not `ImGuiCol_TextDisabled`.
- `text_disabled` against `window_bg` is below 3:1 in 13 of 31 presets:
  blood_moon 2.5, wind_waker 2.5, clean_white 2.6, forest_light 2.6,
  midnight_light 2.6, ocean_light 2.6, off_white 2.6, solarized_light 2.6,
  sunset 2.6, nord 2.8, solarized_dark 2.8, tokyo_night 2.8,
  temple_of_time 2.9.
- Classic YAZE (default) is fine: 0.60 gray on near-black.
- Fix: add `gui::TextMuted()` that uses the theme's `text_secondary`
  (≥ 5:1 in all 31 presets) and migrate hint-text call sites file by file.
  Separately, lift `text_disabled` to ≥ 3:1 in `ApplySmartDefaults`.

### R3. Status colors are unreadable on light themes

Lowest of error/warning/success/info against `window_bg`:
wind_waker 2.0, clean_white 2.2, midnight_light 2.2, ocean_light 2.2,
off_white 2.4, forest_light 2.6, solarized_light 3.0.
Status text (save errors, validation warnings) uses these colors directly.
Fix: darken status colors per light preset, or auto-adjust them to ≥ 4.5:1 in
`ApplySmartDefaults`.

### R4. No type scale

Headings use one-off multipliers of `FontSizeBase`: 1.15, 1.3, 1.35, 1.4, 2.0
(`dashboard_panel.cc:295,609`, `editor_selection_dialog.cc:327,562`,
`proposal_inbox_panel.cc:867`, `planning_editor.cc:813,852`,
`welcome_screen.cc:624`). There is no caption, label or monospace role, so
each panel guesses.

### R5. Icon-only buttons without a tooltip

192 raw `Button`/`SmallButton` calls whose label is only an `ICON_MD_*`
glyph. About 64 have no tooltip, `HOVER_HINT` or `AutoRegisterLastItem` within
16 lines (heuristic; some may set a tooltip further away). Top files:
`overworld/entity/entity.cc` 9 (owner-gated), `dungeon_workbench_room_inspector.cc` 8,
`pixel_editor_panel.cc` 8, `planning_editor.cc` 4, `message_editor_font.cc` 4,
`sprite_editor.cc` 4.

### R6. Hard-coded atlas indices

`dashboard_panel.cc:552` and `editor_selection_dialog.cc:506` pick
`Fonts[2]` (Cousine) or `Fonts[1]` as an "icon font" at `LegacySize`.
`welcome_screen.cc:613` already documents and fixes the same mistake. Indices
shift when a user loads an installed font.

### R7. Japanese merge offset (unverified visually)

`AddJapaneseFont` (`font_loader.cc:157-179`) merges Noto Sans JP at 18 px into
16 px faces with `GlyphOffset.y = 5`. ImGui 1.93 scales merged sources by
18/16, so CJK glyphs draw about 12 % larger than Latin text and about 5 px low.
Check with a Japanese message preview before changing.

### R8. Rasterizer quality

yaze builds stb_truetype only (no `IMGUI_ENABLE_FREETYPE`). FreeType's light
hinting is noticeably crisper at 12–15 px on non-Retina displays.

### R9. No high-contrast preset

None of the 31 presets targets high contrast. solarized_dark (4.7) and
solarized_light (5.1) are the only presets under 7:1 for body text; that is
the Solarized palette by design.

## 3. Default font choice (judgment call — open)

| # | Option | Gets | Costs |
|---|---|---|---|
| 1 | **Inter** (Regular, Medium, SemiBold) + **JetBrains Mono** | Designed for UI at small sizes, tall x-height, clear `Il1` and `0O`; real weights for headings | ~1 MB new assets; both SIL OFL |
| 2 | IBM Plex Sans + IBM Plex Mono | One coherent family; already ship Plex Sans JP | Wider and heavier at 13–14 px; ~1 MB |
| 3 | Keep Karla, use Cousine as the mono role | Zero new assets | Does not improve small-size legibility |
| 4 | System font (SF Pro / Segoe UI) via the installed-font path | Native look | Cannot be bundled (license); differs per OS |

Recommendation: option 1. Ship static instances, not variable fonts —
stb_truetype ignores variation axes.

## 4. Font size control to add

1. **Text roles** — `gui::TextRole { Caption, Body, Label, Subheading,
   Heading, Title, Mono }` and `gui::TextRoleScope(role)` that resolves face +
   size from settings. Replaces the multipliers in R4 and fixes R1.
2. **Separate mono size** — code and hex views often want a different size
   than UI text. One extra setting next to Text size.
3. **Zoom shortcuts** — Cmd/Ctrl `=`, `-`, `0` step `FontScaleMain` through
   the existing presets. Do not bind Ctrl+wheel globally: canvases use wheel
   zoom. Ctrl+wheel inside code and hex views only, scaling the Mono role.
4. **Minimum size floor** — clamp Caption so effective size never drops
   below 11 px at any scale combination.

## 5. What ImGui does not provide

| Gap | Why yaze needs it | Build in yaze | Size |
|---|---|---|---|
| Semantic text roles | One font stack, no roles (R1, R4) | `TextRole` + scope helper in `gui/core` | S–M |
| Contrast guarantees | Themes are free-form (R2, R3) | Contrast lint ctest over `assets/themes`; auto-lift in `ApplySmartDefaults` | S |
| Non-color status cues | Red/green alone fails color-blind users | `gui::StatusBadge(kind, text)` = icon + color + text | S |
| OS accessibility preferences | ImGui does not read macOS Increase Contrast, Reduce Motion, Reduce Transparency | Read `NSWorkspace accessibilityDisplayShould*` at start and on change; map to `reduced_motion`, a high-contrast preset, opaque `WindowBg` | S |
| Visible focus | Nav cursor is thin and only drawn in keyboard mode | Theme the nav cursor color and thickness; draw a focus outline on canvases | S |
| Font fallback chain | Glyphs missing from a user-picked font draw as `?` | Merge a symbol fallback after icons and JP | S |
| Better hinting | stb_truetype only (R8) | Build `imgui_freetype` with light hinting; adds FreeType dependency to CI | M |
| Inline styled text | No bold, italic, link or color spans inside one wrapped paragraph | Small markup renderer for help text, proposal notes, message preview | M |
| Screen reader tree | ImGui exposes nothing to OS accessibility APIs | Bridge the existing `AutoRegisterLastItem` widget registry to `NSAccessibility` on macOS | L — defer |

## 6. Phased plan

| Phase | Work | Estimate | Ownership notes |
|---|---|---|---|
| 1 | Mono role for code/hex/disasm views (R1); `TextRole` helper; fix R6 | ~4 h | `gui/`, `editor/code/`, `emu/debug/` |
| 2 | Contrast ctest + auto-lift (R2, R3); `TextMuted` helper; migrate the 10 heaviest `TextDisabled` files | ~3 h | Themes, `gui/core` |
| 3 | Default font swap (after §3 decision); zoom shortcuts; mono size setting | ~4 h | `settings_panel.cc` is a Codex area — coordinate |
| 4 | Tooltip sweep for ~64 icon-only buttons (R5) | ~2 h | `overworld/` needs a green light |
| 5 | High-contrast presets (R9), macOS accessibility bridge, FreeType, focus outline | 1–2 days | Later |

## Appendix: contrast table

WCAG ratios against `window_bg` blended over `background`. `*` = below target
(body 7, secondary 4.5, disabled 3, text on frame/button 4.5, status 3).

```
theme                    txt   sec   dis txt/frm txt/btn status
blood_moon              17.4   6.0   2.5*   15.4    15.1    3.5
breath_of_the_wild      12.5   7.1   3.4    10.6     5.5    3.6
catppuccin_mocha        11.3   7.4   3.4     9.0     8.7    7.1
clean_white             17.0   6.0   2.6*   15.0    14.3    2.2*
cyberpunk               19.0  11.9   3.4    16.3    16.7    5.3
deep_blue               16.9   7.2   3.9    15.9    12.7    6.7
dracula                 13.4   5.9   3.0     9.5     8.6    4.5
forest                  16.7  10.2   4.5    14.3    12.1    7.3
forest_light            14.3   5.9   2.6*   12.4    12.1    2.6*
gallery_dark            16.1  10.3   4.8    15.1    13.2    8.2
gallery_light           16.6   8.6   4.4    17.8    15.2    6.1
gruvbox                 11.9   7.5   4.4     8.9     6.4    4.7
majoras_moon            14.8   8.2   3.8    13.5     8.9    4.8
maroon                  17.5   8.6   4.0    17.1    14.2    6.0
midnight                17.6  13.2   6.9    14.3     7.8    7.2
midnight_light          15.2   5.9   2.6*   13.8    12.2    2.2*
nord                    10.8   9.2   2.8*    9.0     7.5    3.1
ocean                   16.5   9.9   4.4    13.0     9.1    5.1
ocean_light             14.4   5.9   2.6*   12.8    11.2    2.2*
off_white               13.6   5.3   2.6*   14.4    10.9    2.4*
pure_black              20.1   8.2   3.6    17.9    17.0    5.6
rose_pine               13.4   5.5   3.4    11.8    11.5    3.4
slate_gray              16.1   6.9   3.7    15.5    12.3    6.4
solarized_dark           4.7*  5.6   2.8*    4.6     4.6    3.2
solarized_light          5.1*  5.0   2.6*    4.5     4.5    3.0*
sunset                  17.8   8.3   2.6*   14.7    10.1    4.8
temple_of_time          15.6   6.1   2.9*   13.7    13.4    4.2
tokyo_night             10.6   8.1   2.8*    8.6     6.1    6.5
twilight                15.1  10.0   4.3    13.6     7.6    4.4
wind_waker              13.5   6.4   2.5*   12.3     9.5    2.0*
yaze_tre                17.9  11.7   5.8    16.9     5.1    4.9
```
