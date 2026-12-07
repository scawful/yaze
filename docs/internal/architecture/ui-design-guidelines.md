# YAZE Design Language & Interface Guidelines

This document guides UI work in `yaze`. The
[UI module pattern](editor-ui-module-pattern.md) defines composition; the
[capability plan](../plans/editor-capability-parity-plan.md) defines the editing
workflows to complete. These are design targets, not a claim that all existing
controls already comply. Last reviewed: 2026-12-06.

## 1. Core Philosophy
*   **Keep the editing context visible:** The Workbench canvas, selection inspector, and local tools form one workflow. Use configurable layouts where useful, but do not turn every control into a separate dockable window. Default placement and density are design decisions that need real editing feedback.
*   **Theme Compliance:** **Never** use hardcoded colors (e.g., `ImVec4(1, 0, 0, 1)`). All colors must be derived from the `ThemeManager` or standard `ImGui::GetStyle().Colors`.
*   **Named choices first:** Known sprite, object, item, and property values should have readable names with IDs available alongside them. Use explicit tile/pixel units for position and dimensions. Hexadecimal remains useful for addresses, encoded values, and expert inspection; users should not need to memorize IDs to perform ordinary edits.

## 2. Theming & Colors
*   **Semantic Colors:** Use the theme API already used by the surrounding feature or standard ImGui style colors. Check current call sites before adding theme access; old snippets are not proof that an API exists. Do not introduce a second theme provider during a layout change.
*   **Theme Integrity:** If a custom widget needs a color not in standard ImGui (e.g., "SRAM Modified" highlight), add it to `EnhancedTheme` in `theme_manager.h` rather than defining it locally.
*   **Transparency:** Use `ImGui::GetStyle().Alpha` modifiers for disabled states rather than hardcoded grey values to support dark/light modes equally.

## 3. Layout Structure
The application uses a "VSCode-like" anatomy:
*   **Activity Bar (Left):** Global context switching (Editor, Settings, Agent).
    *   *Rule:* Icons only. No text. Tooltips required.
*   **Sidebar (Left, Docked):** Context-specific tools (e.g., Room List for Dungeon Editor).
    *   *Rule:* Must be collapsible. Width must be persistable.
*   **Primary View (Center):** The canvas or main editor (e.g., Dungeon Workbench).
    *   *Rule:* Selection controls and local tools should preserve the canvas and selected room context. Follow the existing workspace composition; a feature does not require a new central dock node.
*   **Panel Area (Bottom/Right):** Auxiliary tools (Log, Hex Inspector).
    *   *Rule:* Tabbed by default to save space.

## 4. Widget Standards

### A. Input Fields
*   **Hexadecimal:** Use `gui::InputHexByte` / `gui::InputHexWord` wrapper.
    *   *Requirement:* Wheel editing must have a clear hovered/focused owner. Do not consume the same wheel event for a property, canvas zoom, and placement sizing. Follow the placement handler's object-specific sizing semantics rather than applying a universal width/height rule.
    *   *Requirement:* Monospace font is mandatory for hex values.
*   **Text:** Use `gui::InputText` wrappers that handle `std::string` resizing automatically.

### B. Icons
*   **Library:** Use Material Design icons via `ICON_MD_...` macros.
*   **Alignment:** Icons must be vertically aligned with text. Use `ImGui::AlignTextToFramePadding()` before text if the icon causes misalignment.

### C. Containers
*   **Collapsibles:** Prefer `ImGui::CollapsingHeader` for major sections and `ImGui::TreeNode` for hierarchy.
*   **Tabs:** Use `ImGui::BeginTabBar` only for switching between distinct *views* (e.g., "Visual Editor" vs "Text Editor"). Do not use tabs for property categorization (use headers instead).
*   **Tables:** Use `ImGui::BeginTable` with `ImGuiTableFlags_BordersInnerV` for property lists.
    *   *Format:* 2 Columns (Label, Control). Column 1 fixed width, Column 2 stretch.

## 5. Interaction Patterns
*   **Hover:** All non-obvious interactions must have a `gui::Tooltip`.
*   **Context Menus:** Right-click on *any* game object (sprite, tile) must show a context menu.
*   **Drag & Drop:** "Source" and "Target" payloads must be strictly typed (e.g., `"PAYLOAD_SPRITE_ID"`).

## 6. Selector workflow and design ownership

A selector has three separate responsibilities: finding a type, previewing the
choice, and committing an edit. Keep those steps visible and connect the commit
to the existing interaction handler and undo path. Filtering or hovering must
not mutate the room. Cancel must preserve the previous state; a committed edit
must refresh the canvas and inspector together.

For a new named chooser, design the empty/search/no-result states, current-value
display, keyboard navigation, and narrow-width layout together. Show the name
and ID consistently; preserve unsupported or unknown encoded values rather than
silently selecting the first known entry. Category labels must reflect actual
data semantics; legacy numeric ranges need review before reuse.

The maintainer owns these interaction and layout choices. A useful first coding
slice is a searchable sprite-type chooser in
`src/app/editor/dungeon/inspectors/dungeon_entity_inspector.cc`, reusing the
existing mutation handler. The legacy placement selector's layout lives in
`src/app/editor/dungeon/ui/window/sprite_editor_panel.cc`; use it to study current
behavior without treating its categories or fixed widths as the new design.

Agents can first isolate drawing code, remove duplicate implementation, and
check mutation/undo contracts. They should not absorb an explicitly human-owned
feature while doing that preparation. Compiler and tidy success do not establish
layout quality. Record live acceptance at representative widths and scale,
including keyboard and pointer use; screenshots can support that review but
cannot prove focus, wheel, drag, or selection behavior.

## 7. Component Modularization & Architecture Isolation

To keep UI components maintainable, testable in isolation, and ready for future frontend alternatives (e.g. sandboxes, dynamic reloading, or web previews), adhere to these architectural boundaries:

*   **Presentation vs. Domain Separation:** Views (`<feature>_view.{h,cc}`) must only handle layout, styling, and user interaction. They receive const data models or narrow interfaces and emit user intent (callbacks or command objects). Never invoke ROM disk serialization, Asar assembly, or raw ROM buffer mutation directly inside an ImGui draw function.
*   **Decoupled Header Dependencies:** Views must not include monolithic editor headers (such as `overworld_editor.h` or `dungeon_editor_v2.h`). Use focused interface headers, typed accessors, or view-model structs (`<feature>_state.h`). This minimizes compilation fanout and keeps incremental UI rebuilds fast.
*   **Explicit View State:** Transient UI state (search filters, tab selection, scroll positions, active collapse headers) must be stored in an explicit state struct (`<feature>_state.h`) rather than hidden `static` variables inside draw functions. This prevents state collisions across multiple instances and allows clean state reset.
*   **Sandbox & Headless Readiness:** A properly modularized component can be rendered with stub/mock data in `yaze_lab` or headless visual tests without initializing the full emulator, Asar, or a 4 MB ROM image.

## 8. Fast Local UI Development Workflow

To iterate quickly without full rebuilds, worktree churn, or PR waiting:

1. Keep an owned checkout and its CMake cache at the same paths. For ordinary GUI work use the `mac-editor` configure preset. Its build presets select `yaze` or `yaze_lab` in the same directory. Use `mac-ai` for agent features, automation and tests.
2. Run `scripts/agent_build.sh --preset mac-editor --preflight yaze`, then `scripts/agent_build.sh --preset mac-editor yaze`. Substitute `yaze_lab` to build the layout designer and room-navigation fixture. The helper honors laptop build mode. The first configure in a new directory requires the helper's explicit cold-build option.
3. Measure a real source edit. In the Ninja log, separate the changed object, intermediate archive and executable. On the November 23 warm mac-ai Debug checkout, three paired Sprite Directory label edits took 32.70 s median before extraction and 14.35 s afterwards. Both sets forced recompilation through ccache. The post-split graph linked the view's object directly and rebuilt no editor archive. Treat these as checkout measurements.

*   **Visual Inspection:**
    *   *Human Developers:* Launch the built binary directly via `./scripts/dev_start_yaze.sh` or `bin/Debug/yaze.app/Contents/MacOS/yaze` for immediate visual verification and live interaction.
    *   *AI Agents:* Follow the native GUI testing policy in `docs/internal/testing/remote-native-testing.md`. Agents must register exact-app rules on a dedicated Space, preserve user applications, and cleanly terminate processes and windows upon completion.


## 9. Lists, inspectors and Lab fixtures

Keep a named dockable view reachable through the existing window manager. Give each row a domain ID with `PushID` and each translated table column a stable `gui::ColumnLabel` key. The Sprite Directory demonstrates the filter, full-row selection and detail inspector. Keep metadata scans behind the existing explicit action. The ImHex Bookmarks view is a reference for grouping record-specific actions with the selected record. [ImHex Bookmarks source](https://github.com/WerWolv/ImHex/blob/master/plugins/builtin/source/content/views/view_bookmarks.cpp)

For dungeon art views and review sheets, take the location from an author-confirmed name or the project room labels. Use the room ID when a name is unavailable. Identify the preview kit, palette and affected rooms separately. A kit can serve several locations or only part of a dungeon. Distinguish a current render from planned art.

Use the same production draw function in Lab and the editor. Lab's Room List supplies a room ID and a navigation callback to `DungeonRoomNavWidget::Draw`. It can exercise direct hexadecimal entry, neighbor buttons and disabled edges without opening a ROM. Prefer Yaze's existing icon, tooltip, ID-scope and style helpers when adding controls.

For a single-widget iteration, run `build/presets/mac-editor/bin/Debug/lab --room-navigation`. To capture the same fixture without opening a desktop window, run `SDL_VIDEODRIVER=dummy build/presets/mac-editor/bin/Debug/lab --room-navigation --snapshot-bmp /tmp/room-navigation.bmp`.

The Overworld Tile16 selector keeps the usage filter on the first row. Tile actions live beside it. Search and view settings occupy a second row, so the tile grid keeps its width. Show action availability when the menu opens. For asset lists, right-click targets the clicked asset, Edit opens its existing editor, and New works from either a row or empty space. Each detached surface owns its hover, scroll and keyboard focus while document edits and undo belong to the session.

Run `build/presets/mac-editor/bin/Debug/lab --tile16-selector` to try the production toolbar and tile grid on a 64-tile indexed fixture. For a 240 px preview without a native window, use `SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software build/presets/mac-editor/bin/Debug/lab --tile16-selector --snapshot-bmp /tmp/tile16.bmp`.

## 10. Next build boundaries

| Candidate | First extraction and reason | Acceptance |
| --- | --- | --- |
| Overworld tile selectors | The usage toolbar and slot model share a small target with Lab. The registered view, atlas selection, sort, scope and range actions compile in a separate object target. Next, expose the production view settings in the fixture. | Confirm a change to the shared toolbar relinks the Lab or editor without rebuilding the editor archive. |
| Dungeon inspectors | `yaze_dungeon_inspectors` owns the six inspector implementations and the two Workbench room-inspector files. The editor owns ROM writes, undo and session state. | A label edit recompiles one inspector and links the executable. Run the room edit, selection, connection and transfer lifecycle suites to check edits across undo, save and reopen. |
| Panel registration | Give each optional domain one explicit registration entry point, first for a single small domain. | Compare the registered IDs and factories in the app and the GUI tests on macOS and Windows before removing force-load. |

On November 23, three matching `DungeonEntityInspector` label edits in a warm macOS `mac-ai` Debug build took **40.35 s median before the split and 23.40 s after**. Each run forced recompilation through ccache, used one background worker and built `yaze`. Ninja recorded a median 25.06 s to repack `libyaze_editor.a` before extraction. All three post-split edits omitted that step. Other builds shared the host during measurement.

Choose the next extraction using the cost of a representative edit. A static target boundary helps only when its consumers can link without repacking the parent archive. Shared-header edits need their own measurement.

## 11. Interaction Craft, Motion, Continuity & AI UX Standards

The sections below codify the interaction, motion, state-continuity, visual-craft,
and cross-platform primitives shipped across Desktop, iOS Companion, and Web/WASM.
Reuse these building blocks rather than re-inventing ad-hoc timers, colors, or
focus hacks.

### A. Interaction Feel & Precision
*   **Pointer FSM, hysteresis & cancellation:** Route canvas pointer drags through `gui::CanvasInteractionHandler` (`src/app/gui/canvas/canvas_interaction_handler.h`) with drag-threshold hysteresis, active pointer capture, and `Esc` / right-click cancellation that restores pre-drag state without dirtying the document.
*   **Touch inertia & rubber-banding:** Use `gui::TouchInput` (`src/app/gui/core/touch_input.h`) and `gui::CanvasTouchHandler` (`src/app/gui/canvas/canvas_touch_handler.h`) for `dt`-normalized 60 Hz-reference exponential inertia, pan/pinch/rotate disambiguation, rubber-band boundary clamping, and unified gesture cancellation (`CancelActiveGesture()`).
*   **Precision resize & splitters:** Use `gui::ResizeHandles` (`src/app/gui/widgets/resize_handles.h`) and `gui::PanelSplitter` (`src/app/gui/widgets/panel_splitter.h`), which expand hit slop (`>= 20–24 px`) under `DensityPreset::kComfortable` or touch mode while keeping visual chrome crisp, enforce drag deadband hysteresis, and cancel cleanly on `Esc` to restore pre-drag dimensions.
*   **Zoom ergonomics & true-size defaults:** Keep canvas editors aligned on the 15-stop `kOverworldZoomStops` ladder (`0.25x`–`5.0x`, passing cleanly through `1.0x` / `100%` in `src/app/editor/overworld/ui/ui_constants.h`), open maps at true `100%` (`1:1`) size by default instead of auto-zooming out, accept `Ctrl` or `Cmd/Super` + wheel, and wire `0` / `Cmd+0` / `Ctrl+0` to `CanvasNavigationManager::ResetZoomToTrueSize()` (`src/app/editor/overworld/canvas/canvas_navigation_manager.h`), reserving `Zoom to fit` for explicit actions (`Shift+0`).

### B. Responsiveness & Motion
*   **Interruptible spring physics:** Use `gui::Animator::AnimateSpring()` and `gui::Animator::RetargetPanelTransition()` (`src/app/gui/animation/animator.h`) for drawers, spatial arrival offsets, and panel transitions so mid-flight retargeting preserves velocity continuity and strictly honors `reduced_motion_` (instant snap when enabled).
*   **List virtualization & frame stability:** Clip large browsers, tables, and icon/font/sprite grids with `ImGuiListClipper` (passing `clipper.IncludeItemByIndex(...)` when scrolling to an off-screen selection) — see `SpriteDirectoryView`, `IconBrowser`, `FontPicker`, `RoomTagEditorPanel`, and `UICoordinator::DrawCommandPalette()`.
*   **Hover-intent dwell:** Gate heavyweight inspector/pixel popups behind a short dwell delay and deadband (with instant toggle or `Alt`-peek fallback), as in `PixelEditorPanel`, `TileSelectorWidget::ShouldShowHoverTooltip`, and `src/web/components/pixel_inspector.js`.

### C. State Continuity & Mode Safety
*   **Session restoration:** Persist per-panel scroll offsets (`panel_scroll_y`, sanitized against NaN/Inf/negative values), per-panel search filters (`panel_filters`), and `active_right_drawer_tab` in `SessionRestoreState` (`src/app/editor/session_restore.h`) with strict backward-compatible JSON defaults.
*   **Shortcut & focus gates:** Gate all bare-key and editor-local shortcuts on window focus, `!ImGui::GetIO().WantTextInput`, `!ImGui::IsAnyItemActive()`, and `!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)` (see `gui::EditorKeyGuard` in `src/app/gui/core/ui_helpers.h`, `ShouldHandleTile16EditorShortcuts`, and `ShouldHandleEmulatorShortcuts`). Auto-focus primary search/form inputs on modal open, submit valid forms on `Enter`, and restore prior window focus on `Esc` cancel.
*   **Buffered edits & destructive confirmations:** Buffer in-progress identity/document edits rather than mutating live state per keystroke (`PlanningEditor` ID drafts, `AssemblyEditor` dirty-tab close confirmation, `SettingsPanel` deferred save, `InputHandler` rebind drafts).
*   **Gulf of evaluation (disabled reasons):** Never leave a disabled button unexplained. Always pair `gui::DisabledScope` with `gui::DisabledTooltip(...)` or `ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)` stating the exact precondition.
*   **RAII guards & ImGui 1.93 compliance:** Always use `src/app/gui/core/style_guard.h` scopes (`StyleColorGuard`, `StyleVarGuard`, `DisabledScope`, `IdScope`, `FontScope`, `TextWrapScope`) — never raw `PushStyle*`/`BeginDisabled`/`PushID`/`PushFont`/`PushTextWrapPos`. Use `ImGuiChildFlags_None` / `ImGuiChildFlags_Borders` (never obsolete `BeginChild(..., bool)`) and `ImGui::GetStyle().FontScaleMain` (never `FontGlobalScale`). Both `scripts/agents/imgui-literal-audit.sh` and `scripts/dev/editor-guardrails.sh` enforce these budgets at `EXIT 0`.

### D. Visual Craft, Perceptual Uniformity & Accessibility
*   **Perceptual color math (OKLab):** Derive hover/elevation/mixed colors and verify WCAG contrast across dark and light themes with `gui::RgbToOklab`, `gui::AdjustPerceptualLightness`, `gui::MixOklab`, and `gui::ContrastRatio` (`src/app/gui/core/color.h`) alongside `ThemeManager`. Show side-by-side before/after swatches and tabular RGB555/RGB888/OKLab `L` readouts (`DrawColorBeforeAfterComparison`, `DrawPaletteColorReadout` in `src/app/gui/widgets/palette_editor_widget.h`).
*   **Optical centering & icon buttons:** Use `gui::CenteredIconButton` / `gui::SmallIconButton` (`src/app/gui/widgets/centered_icon_button.h`) for single-glyph icon buttons (applying automatic optical nudges for asymmetric icons like play/skip/chevrons without clipping). Use `gui::DrawEmptyState` (`src/app/gui/widgets/empty_state.h`) for empty and zero-search states — it optically centers blocks near `kEmptyStateOpticalVerticalBias` (`45%` vertical midpoint) on a strict 4/8 px rhythm and pairs with a 1-click `Clear filter` action.
*   **Tabular figures & baseline alignment:** Wrap live coordinates, hex IDs, addresses, frame/cycle counters, sizes, timestamps, and match counts (`N / M`) in `gui::ScopedTabularFont` (`src/app/gui/core/font_roles.h`). Align icons, proportional labels, and monospace readouts onto one baseline via `gui::AlignIconLabelBaseline`, `gui::DrawAlignedHexBadge`, and `gui::DrawAlignedTabularReadout` (`src/app/gui/core/ui_helpers.h`).
*   **Dynamic type size & faceted scent:** Size columns, inputs, and buttons from `ImGui::GetFrameHeight()`, `ImGui::GetFontSize()`, and `ImGui::CalcTextSize()` (e.g., `ComputePropertyLabelColumnWidth` in `src/app/gui/widgets/property_inspector.h`). Provide faceted category chips (`CommandPalette::BuildCategoryFacets`), query match-span highlighting (`CommandPalette::ComputeMatchSpans`), and non-color-only status icons + text labels.

### E. AI, iOS Companion & Web/WASM Parity
*   **Adjustable autonomy & trust calibration:** Expose explicit `AgentAutonomyMode` (`Suggest Only` / `Stage Proposal` / `Auto-Verify` in `src/app/editor/agent/agent_ui_controller.h` and `src/web/core/ai_manager.js`), non-color-only trust calibration cues (`Verified` / `Needs review` / `Unverified` / `Cancelled`) across Desktop `ReviewBoardsView`, iOS `ProposalDetailView`, and Web `ai_manager.js`, plus `AbortController` in-flight request cancellation and bottom-pinned scroll anchoring (`terminal.js` / chat logs).
*   **iOS Companion (`src/ios/iOS/`):** Honor `CompanionHaptics` (`DesktopAPIClient.swift`), `>= 44 pt` hit targets, Dynamic Type, `prefers-reduced-motion`, non-color-only sync/offline badges, and an offline triage queue so review actions work cleanly without a live desktop connection.
*   **Web/WASM (`src/web/` & `src/app/platform/wasm/`):** Keep `src/web/pwa/coi-serviceworker.js` Network-First (`yaze-cache-v6`) for HTML/JS/WASM with offline fallback (`pwa/offline.html` + `GET_CACHE_STATUS`), export `SetCanvasZoom` / `GetCanvasZoom` / `ResetCanvasView` from `wasm_control_api.{h,cc}`, intercept `#canvas` `Ctrl/Cmd+wheel` and `Ctrl/Cmd+=/-/0` so the browser never zooms the page instead of the canvas, and guard destructive local storage deletions with explicit confirmation (`file_manager_ui.js`).

### F. Compact UX Prompt Vocabulary Checklist

Use these exact terms in future design briefs, reviews, and agent prompts so intent maps directly to shipped yaze primitives:

| Domain | Terms to Cite |
| --- | --- |
| **Interaction feel** | Pointer capture, drag hysteresis / deadband, `Esc` pointer cancellation, touch hit slop (`>= 20–44 px`), `dt`-normalized inertia, rubber-banding, 15-stop zoom ladder + `100%` (`1:1`) default & reset |
| **Motion & perf** | Interruptible springs (`AnimateSpring`), velocity continuity, `reduced_motion_`, `ImGuiListClipper` virtualization, hover-intent dwell, bottom-pinned scroll anchoring |
| **Mode safety** | `WantTextInput` + `!any_popup` shortcut gates, auto-focus on modal open, focus restoration on `Esc`, buffered drafts, dirty-tab / destructive confirmation, disabled-reason tooltips (`AllowWhenDisabled`) |
| **Visual craft** | OKLab perceptual lightness / contrast (`ContrastRatio`), `ThemeManager` tokens, `style_guard.h` RAII scopes, optical centering (`45%` vertical bias, `CenteredIconButton`), `ScopedTabularFont`, baseline alignment, font-relative dynamic type sizing |
| **Navigation & AI** | Information scent, faceted filter chips, match-span highlighting, 1-click `Clear filter` empty state, `SessionRestoreState`, `AgentAutonomyMode`, non-color-only trust calibration, offline-first / eventual consistency |
