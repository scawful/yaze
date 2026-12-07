#ifndef YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_UX_HELPERS_H_
#define YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_UX_HELPERS_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/types/span.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/gfx/core/bitmap.h"
#include "imgui/imgui.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {

// Input flags for PixelEditorPanel single-key / chord shortcut gating.
struct PixelEditorShortcutGateInput {
  bool editor_keys_allowed = true;
  bool window_focused = false;
  bool want_text_input = false;
  bool any_item_active = false;
  bool any_popup_open = false;
};

// Returns true only when PixelEditorPanel owns keyboard input cleanly without
// fighting active text inputs, active widgets, or open popups/modals.
bool ShouldHandlePixelEditorShortcuts(const PixelEditorShortcutGateInput& in);

// Returns true for bare `0`, `Cmd+0`, or `Ctrl+0` (including Keypad0) without
// Alt or Shift held.
bool IsPixelZoomResetShortcut(bool key_0_pressed, bool key_ctrl, bool key_super,
                              bool key_alt, bool key_shift);

// Returns true when an active pixel drag/stroke/shape gesture should abort
// cleanly and restore the pre-stroke snapshot without polluting Undo.
// Triggers on Escape or plain Right-Click (not Shift+Right-Click context menu)
// while not typing in a text field.
bool ShouldCancelPixelStroke(bool is_drawing, bool want_text_input,
                             bool esc_pressed, bool right_clicked,
                             bool shift_held);

struct PixelPoint {
  int x = 0;
  int y = 0;

  bool operator==(const PixelPoint&) const = default;
};

struct PixelSymmetryBounds {
  int min_x = 0;
  int min_y = 0;
  int max_x = 0;
  int max_y = 0;

  bool operator==(const PixelSymmetryBounds&) const = default;
};

// Computes clamped symmetry cell bounds for a cursor coordinate.
PixelSymmetryBounds ComputePixelSymmetryBounds(int x, int y,
                                               PixelSymmetryScope scope,
                                               bool selection_active, int sel_x,
                                               int sel_y, int sel_w, int sel_h,
                                               int canvas_w, int canvas_h);

// Computes deduplicated paint targets for a cursor position under the active
// symmetry mode (primary cursor first, followed by mirrored targets in-bounds).
std::vector<PixelPoint> ComputePixelSymmetryTargets(
    int x, int y, PixelSymmetryMode mode, const PixelSymmetryBounds& bounds);

// Tight bounding box of pixels mutated across an Undo/Redo step.
struct PixelMutationBounds {
  int min_x = 0;
  int min_y = 0;
  int max_x = 0;
  int max_y = 0;
  int changed_pixels = 0;

  bool operator==(const PixelMutationBounds&) const = default;
};

// Compares before/after indexed pixel buffers and returns the tight bounding
// box of changed pixels, or std::nullopt if buffers are invalid or identical.
std::optional<PixelMutationBounds> ComputePixelMutationBounds(
    absl::Span<const uint8_t> before, absl::Span<const uint8_t> after,
    int width, int height);

// Restores all mutated pixels inside an open GraphicsSheetStore::Edit back to
// its pre-stroke snapshot. Returns the number of restored pixels.
int RestoreSheetPixelsToSnapshot(zelda3::GraphicsSheetStore::Edit& edit);

// Transient Undo/Redo bounding-box change-ping state.
struct PixelChangePingState {
  static constexpr double kDefaultDurationSec = 0.65;
  static constexpr double kReducedMotionDurationSec = 0.45;

  bool active = false;
  uint16_t sheet_id = 0;
  std::optional<uint64_t> scratch_asset_id;
  PixelMutationBounds bounds{};
  double start_time = 0.0;
  double duration = kDefaultDurationSec;

  void Trigger(uint16_t target_sheet, std::optional<uint64_t> target_scratch_id,
               const PixelMutationBounds& dirty_bounds, double now_sec,
               double duration_sec = kDefaultDurationSec);
  void Clear();
  bool MatchesTarget(uint16_t target_sheet,
                     std::optional<uint64_t> target_scratch_id) const;

  // Returns outline alpha in [0, 1] at `now_sec`. Honors reduced motion by
  // holding a steady subtle alpha instead of pulsing/expanding.
  float AlphaAt(double now_sec, bool reduced_motion) const;
};

// Tracks undo/redo stack transitions so both toolbar Undo/Redo clicks and
// global Cmd/Ctrl+Z / Cmd/Ctrl+Shift+Z shortcuts emit an exact dirty-bounds
// change-ping without false positives during normal drawing strokes.
struct PixelHistoryPingObserver {
  bool initialized = false;
  uint16_t last_sheet_id = 0;
  std::optional<uint64_t> last_scratch_id;
  int last_width = 0;
  int last_height = 0;
  size_t last_undo_size = 0;
  size_t last_redo_size = 0;
  std::vector<uint8_t> last_pixels;

  // Synchronizes baseline without triggering a ping (call after EndStroke()).
  void Sync(uint16_t sheet_id, std::optional<uint64_t> scratch_id,
            absl::Span<const uint8_t> current_pixels, int width, int height,
            size_t undo_size, size_t redo_size);

  // Observes the current frame's pixels + undo/redo depths; triggers `ping`
  // when an Undo or Redo transition mutates the active target.
  bool Observe(uint16_t sheet_id, std::optional<uint64_t> scratch_id,
               absl::Span<const uint8_t> current_pixels, int width, int height,
               size_t undo_size, size_t redo_size, bool is_drawing,
               double now_sec, PixelChangePingState* ping);
};

// Draws the symmetry axis line(s) and subtle cell frame on the canvas overlay.
void DrawPixelSymmetryAxisGuide(ImDrawList* draw_list, ImVec2 canvas_origin,
                                float zoom, PixelSymmetryMode mode,
                                const PixelSymmetryBounds& bounds);

// Draws the line/rectangle drag preview overlay.
void DrawPixelShapeDragPreview(ImDrawList* draw_list, ImVec2 start_screen,
                               ImVec2 end_screen, PixelTool tool);

// Draws the live primary brush footprint plus any mirrored symmetry cursor
// footprints using theme-derived semantic tokens.
void DrawPixelBrushAndSymmetryPreview(ImDrawList* draw_list,
                                      ImVec2 canvas_origin, float zoom,
                                      int cursor_x, int cursor_y, int canvas_w,
                                      int canvas_h, PixelTool tool,
                                      int brush_size, PixelSymmetryMode mode,
                                      const PixelSymmetryBounds& bounds);

// Draws the Undo/Redo bounding-box change-ping highlight on the canvas.
void DrawPixelChangePing(ImDrawList* draw_list, ImVec2 canvas_origin,
                         float zoom, PixelChangePingState* ping,
                         uint16_t sheet_id,
                         std::optional<uint64_t> scratch_asset_id,
                         double now_sec, bool reduced_motion);

// Draws the View popover controls for the Actual-Size 16x16 preview overlay.
void DrawActualSizePreviewControls(bool* show_preview, int* preview_scale);

// Draws a compact floating Actual-Size (1x / 2x / both) 16x16 SNES tile
// preview pinned to the bottom-right corner of the canvas viewport when zoomed
// in (>= 4x), so artists can verify native pixel readability while editing.
// `preview_scale`: 1 = 1x (16x16), 2 = 2x (32x32), 0 = both 1x and 2x.
void DrawActualSizeTilePreviewOverlay(ImDrawList* draw_list,
                                      ImVec2 viewport_min, ImVec2 viewport_size,
                                      const gfx::Bitmap& sheet, int cursor_x,
                                      int cursor_y, int preview_scale);

// Draws the theme-derived checkerboard backdrop for transparent pixels.
void DrawPixelTransparencyGrid(ImDrawList* draw_list, ImVec2 canvas_origin,
                               float canvas_width, float canvas_height);

// Draws the cursor crosshair and active pixel focus outline.
void DrawPixelCursorCrosshair(ImDrawList* draw_list, ImVec2 canvas_origin,
                              ImVec2 canvas_size, ImVec2 cursor_screen,
                              float zoom);

// Draws the 1-pixel grid (>= 6x zoom) and 16x16 tile boundary grid.
void DrawPixelCanvasGrids(ImDrawList* draw_list, ImVec2 canvas_origin,
                          float canvas_width, float canvas_height, float zoom,
                          bool show_pixel_grid, bool show_tile_boundaries);

// Draws a transient focus-tile highlight (honoring reduced_motion).
void DrawPixelTileHighlight(ImDrawList* draw_list, ImVec2 canvas_origin,
                            float zoom, const gfx::Bitmap& sheet,
                            TileHighlight* highlight, uint16_t current_sheet_id,
                            double now_sec, bool reduced_motion,
                            bool show_hover_details);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_UX_HELPERS_H_
