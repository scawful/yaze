#ifndef YAZE_APP_EDITOR_OVERWORLD_CANVAS_NAVIGATION_MANAGER_H
#define YAZE_APP_EDITOR_OVERWORLD_CANVAS_NAVIGATION_MANAGER_H

#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "rom/rom.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {

// Forward declarations
class OverworldEntityRenderer;

/// Turns wheel/trackpad deltas into pan steps that land on whole detents.
///
/// Pure state machine (no ImGui calls) so the feel is unit-testable. Input
/// below the deadzone is ignored, direction reversals drop the residual, and
/// the residual is discarded once input stops for kOverworldWheelIdleResetSec.
struct StickyWheelPan {
  ImVec2 residual{0.0f, 0.0f};
  float idle_seconds = 0.0f;

  /// @param wheel  io.MouseWheelH / io.MouseWheel (positive = left / up).
  /// @param step_px  pixels per wheel unit (a multiple of snap_px).
  /// @param snap_px  detent size in screen pixels.
  /// @return scroll delta in screen pixels, always a multiple of snap_px.
  ImVec2 Consume(ImVec2 wheel, float dt, float step_px, float snap_px);
};

/// Scroll that keeps the content point under @p anchor (viewport-local px)
/// fixed while the scale changes from @p old_scale to @p new_scale.
ImVec2 ScrollForZoomAtAnchor(ImVec2 scroll, ImVec2 anchor, float old_scale,
                             float new_scale);

/// Step @p scale along the pixel-art-preserving kOverworldZoomStops ladder.
///
/// Stepping in moves to the next stop strictly above @p scale; stepping out
/// moves to the previous stop strictly below @p scale. Scales already below
/// the lowest preset stop stay at their current scale on zoom-out (never
/// jumping upward) and snap onto the first stop on zoom-in.
inline float NextOverworldZoomStop(float scale, int steps,
                                   float min_zoom = kOverworldMinZoom,
                                   float max_zoom = kOverworldMaxZoom) {
  if (!(scale > 0.0f) || steps == 0) {
    return scale;
  }
  constexpr float kEps = 1e-4f;
  const float clamped_min = std::max(min_zoom, 0.01f);
  const float clamped_max = std::max(clamped_min, max_zoom);
  float result = scale;
  if (steps > 0) {
    for (int step = 0; step < steps; ++step) {
      float next = clamped_max;
      bool found = false;
      for (float stop : kOverworldZoomStops) {
        if (stop < clamped_min - kEps || stop > clamped_max + kEps) {
          continue;
        }
        if (stop > result + kEps) {
          next = stop;
          found = true;
          break;
        }
      }
      result = found ? next : std::max(result, clamped_max);
    }
  } else {
    for (int step = 0; step < -steps; ++step) {
      float prev = result;
      bool found = false;
      for (auto it = kOverworldZoomStops.rbegin();
           it != kOverworldZoomStops.rend(); ++it) {
        const float stop = *it;
        if (stop < clamped_min - kEps || stop > clamped_max + kEps) {
          continue;
        }
        if (stop < result - kEps) {
          prev = stop;
          found = true;
          break;
        }
      }
      result = found ? prev : std::min(result, kOverworldZoomStops.front());
    }
  }
  return std::clamp(result, clamped_min, clamped_max);
}

/// Snap @p scale to the nearest stop in kOverworldZoomStops when it falls
/// within @p snap_tolerance of that stop, while clamping to
/// [@p min_zoom, @p max_zoom]. Scales farther away from any stop are preserved.
inline float SnapOverworldZoomStop(
    float scale, float snap_tolerance = kOverworldZoomSnapTolerance,
    float min_zoom = kOverworldMinZoom, float max_zoom = kOverworldMaxZoom) {
  if (!std::isfinite(scale) || !(scale > 0.0f)) {
    return std::clamp(1.0f, std::max(min_zoom, 0.01f),
                      std::max(std::max(min_zoom, 0.01f), max_zoom));
  }
  const float clamped_min = std::max(min_zoom, 0.01f);
  const float clamped_max = std::max(clamped_min, max_zoom);
  const float clamped = std::clamp(scale, clamped_min, clamped_max);
  if (!(snap_tolerance > 0.0f)) {
    return clamped;
  }
  constexpr float kEps = 1e-4f;
  float best = clamped;
  float best_dist = snap_tolerance + kEps;
  for (float stop : kOverworldZoomStops) {
    if (stop < clamped_min - kEps || stop > clamped_max + kEps) {
      continue;
    }
    const float dist = std::fabs(clamped - stop);
    if (dist < best_dist) {
      best_dist = dist;
      best = stop;
    }
  }
  return std::clamp(best, clamped_min, clamped_max);
}

/// Input snapshot for Overworld wheel gesture disambiguation.
struct OverworldWheelNavInput {
  bool canvas_window_hovered = false;
  bool pan_active = false;
  bool want_text_input = false;
  bool any_popup_open = false;
  bool other_item_active = false;
  bool zoom_modifier = false;
  float wheel_x = 0.0f;
  float wheel_y = 0.0f;
};

enum class OverworldWheelAction {
  kIgnore,
  kZoom,
  kPan,
};

/// Pure gesture disambiguation for Overworld viewport wheel events.
/// Never steals wheel input from text fields, open popups, or other active
/// widgets, and cleanly separates Cmd/Ctrl+wheel zoom from plain wheel pan.
inline OverworldWheelAction ResolveOverworldWheelAction(
    const OverworldWheelNavInput& input) {
  if (!input.canvas_window_hovered || input.pan_active ||
      input.want_text_input || input.any_popup_open ||
      input.other_item_active) {
    return OverworldWheelAction::kIgnore;
  }
  if (input.zoom_modifier) {
    return (std::isfinite(input.wheel_y) && std::fabs(input.wheel_y) > 0.0f)
               ? OverworldWheelAction::kZoom
               : OverworldWheelAction::kIgnore;
  }
  const bool has_pan =
      (std::isfinite(input.wheel_x) && std::fabs(input.wheel_x) > 0.0f) ||
      (std::isfinite(input.wheel_y) && std::fabs(input.wheel_y) > 0.0f);
  return has_pan ? OverworldWheelAction::kPan : OverworldWheelAction::kIgnore;
}

/// Scale after @p steps multiplications by @p factor. Negative steps divide,
/// so zoom-out is the inverse of zoom-in at the same factor.
inline float ZoomScaleAfterSteps(float scale, int steps, float factor) {
  if (!(scale > 0.0f) || steps == 0 || !(factor > 0.0f)) {
    return scale;
  }
  float result = scale;
  if (steps > 0) {
    for (int i = 0; i < steps; ++i) {
      result *= factor;
    }
  } else {
    for (int i = 0; i < -steps; ++i) {
      result /= factor;
    }
  }
  return result;
}

/// Screen pixels for one tile8 detent at @p scale. Rounded to a whole pixel
/// so wheel pans agree with the integer scroll clamp and stay on one phase
/// after a fractional (multiplicative) zoom.
inline float OverworldPanSnapScreenPx(float scale) {
  const float tile = kOverworldPanSnapMapPx * (scale > 0.0f ? scale : 0.0f);
  const float rounded = std::round(tile);
  return rounded < 1.0f ? 1.0f : rounded;
}

/// One mouse-wheel notch of pan, in whole detents of OverworldPanSnapScreenPx.
inline float OverworldWheelPanStepPx(float scale) {
  const float snap = OverworldPanSnapScreenPx(scale);
  const float notches = std::round(kOverworldWheelPanPx / snap);
  const float step = (notches < 1.0f ? 1.0f : notches) * snap;
  return step < snap ? snap : step;
}

/// True when focus is on the map-properties surface: its window (matched by
/// title anywhere in the parent chain), any open popup, or an active text
/// field. Canvas hover must not retarget the edited map in that case.
inline bool PropertiesSurfaceIsFocused(bool text_input, bool any_popup,
                                       std::string_view window_chain) {
  if (text_input || any_popup) {
    return true;
  }
  return window_chain.find("Map Properties") != std::string_view::npos;
}

/// Hover never replaces the map whose properties are shown. @p
/// properties_focused is part of the contract: a focused properties panel or
/// popup is not a way back into hover-follow. Explicit clicks and keyboard
/// navigation do not go through this predicate. current_map_lock_ still
/// blocks callers that pass respect_pin.
inline bool HoverMayReplaceEditedMap(bool properties_focused) {
  // properties_focused is part of the contract even though hover never
  // selects: a focused properties panel is not an exception that turns
  // hover back into selection.
  (void)properties_focused;
  return false;
}

// =============================================================================
// CanvasNavigationManager
// =============================================================================
//
// Extracted from OverworldEditor to encapsulate all canvas navigation logic:
//   - Map hover detection and lazy loading (CheckForCurrentMap)
//   - Pan and zoom controls
//   - Map interaction (context menus, lock toggle)
//   - Background preloading of adjacent maps
//   - Blockset selector synchronization
//
// The manager holds pointers to shared editor state (via NavigationContext)
// and uses callbacks for operations that remain in the editor (e.g. map
// refresh, texture creation).
// =============================================================================

/// @brief Shared state pointers that the navigation manager reads/writes.
struct CanvasNavigationContext {
  // Canvas references
  gui::Canvas* ow_map_canvas = nullptr;

  // Data model
  zelda3::Overworld* overworld = nullptr;
  Rom* rom = nullptr;

  // Selection state (mutable pointers into editor fields)
  int* current_map = nullptr;
  int* current_world = nullptr;
  int* current_parent = nullptr;
  int* current_tile16 = nullptr;
  int* hovered_map = nullptr;

  // Mode state
  EditingMode* current_mode = nullptr;
  bool* current_map_lock = nullptr;
  bool* is_dragging_entity = nullptr;

  // Graphics
  std::array<gfx::Bitmap, zelda3::kExpandedMapCount>* maps_bmp = nullptr;
  gfx::Tilemap* tile16_blockset = nullptr;

  // Widgets (read-only pointer to editor's unique_ptr)
  std::unique_ptr<gui::TileSelectorWidget>* blockset_selector = nullptr;

  // Project-only surfaces can be smaller than a full world.
  std::optional<ImVec2> content_size;
};

/// @brief Callbacks for operations that remain in the OverworldEditor.
struct CanvasNavigationCallbacks {
  // Display-only project maps have no OverworldMap in the ROM model.
  std::function<int()> displayed_map_count;
  std::function<bool(int)> is_project_terrain_map;
  std::function<int()> editable_tile16_count;
  std::function<void()> refresh_overworld_map;
  std::function<absl::Status()> refresh_tile16_blockset;
  std::function<void(int)> ensure_map_texture;
  std::function<void(int, bool)> select_map_for_editing;
  std::function<bool()> pick_tile16_from_hovered_canvas;
  /// Returns true if an entity is currently hovered (for pan suppression).
  std::function<bool()> is_entity_hovered;
  /// Opens (and focuses) the Map Properties window. Double-click target.
  std::function<void()> open_map_properties;
  /// Supplies the active canvas layout (Single world vs Unified).
  std::function<OverworldCanvasLayout()> canvas_layout;
};

/// One frame of canvas mouse input, reduced to what map selection needs.
struct MapClickInput {
  EditingMode mode = EditingMode::MOUSE;
  bool left_released = false;
  bool left_dragged = false;  // Moved past the drag threshold while down.
  // The left press this release ends also landed on this canvas, on the map
  // now under the cursor. False for a press that dismissed a popup or menu,
  // or began on another window or another map.
  bool left_press_owned = false;
  bool right_clicked = false;
  bool shift = false;
  bool entity_hovered = false;
};

/// True when this input is an explicit "make the map under the cursor the
/// current map" click: a Select-tool left click that did not pan and whose
/// press also landed on this canvas and map (on release), or a paint-tool
/// right click (which also samples the Tile16). Shift+right-click opens the
/// map menu instead. Explicit clicks select even when the map is pinned; the
/// pin then holds the clicked map.
bool IsMapSelectClick(const MapClickInput& input);

class CanvasNavigationManager {
 public:
  CanvasNavigationManager() = default;

  /// @brief Initialize with shared state and callbacks.
  void Initialize(const CanvasNavigationContext& context,
                  const CanvasNavigationCallbacks& callbacks);

  // ===========================================================================
  // Map Detection and Loading
  // ===========================================================================

  /// @brief Detect which map the mouse is over, trigger lazy loading, draw
  /// the selection outline, and refresh textures if modified.
  absl::Status CheckForCurrentMap();

  // Update the hover highlight from scaled canvas-local coordinates.
  // Does not change the edited map. Separate from rendering so all edit
  // modes share the same tracking policy.
  std::optional<int> TrackMapAtCanvasPosition(ImVec2 scaled_position);

  // ===========================================================================
  // Map Interaction
  // ===========================================================================

  /// @brief Click selection (see IsMapSelectClick) and double-click to open
  /// properties. The paint-tool right-click sample itself happens in
  /// TilePaintingManager. Middle-drag only pans.
  void HandleMapInteraction();

  /// @brief Make the map under the cursor the current map, ignoring the pin
  /// (the pin, if on, then holds this map). Large areas: any quadrant selects
  /// its parent area's properties. Returns false when no map is under it.
  bool SelectMapUnderCursor();

  // ===========================================================================
  // Pan and Zoom
  // ===========================================================================
  //
  // All scrolling of the canvas child goes through this manager:
  //   BeginCanvasViewport()  immediately before BeginChild: applies zoom,
  //                          drag pan and wheel input via SetNextWindowScroll
  //                          so the frame draws with its final scroll.
  //   EndCanvasViewport()    inside the child after BeginCanvas: records the
  //                          viewport rect, scroll and hover for next frame.
  // The child is created with ImGuiWindowFlags_NoScrollWithMouse so ImGui's
  // own fractional wheel scroll never runs on the canvas.

  void BeginCanvasViewport();
  void EndCanvasViewport(bool canvas_item_hovered);

  /// @brief Increase canvas zoom by one toolbar/keyboard step (view center).
  void ZoomIn();

  /// @brief Decrease canvas zoom by one toolbar/keyboard step (view center).
  void ZoomOut();

  /// @brief Scale so the whole current world fits the viewport.
  void ZoomToFit();

  /// @brief Set zoom scale directly, anchored at the viewport center.
  void SetZoomScale(float new_scale);

  /// @brief Reset zoom to exact 100% (1:1 true map size), keeping the view
  ///        centered sensibly (or centered on the active map when leaving an
  ///        overview fit).
  void ResetZoomToTrueSize();

  /// @brief Reset scroll to top-left and scale to 1.0.
  void ResetOverworldView();

  /// @brief Center the viewport on the current map.
  void CenterOverworldView();

  /// @brief Center the viewport on @p map_id (same world grid).
  void CenterOnMap(int map_id);
  void CenterOnWorldTile(int world_x, int world_y);
  void ScrollToWorldBlock(int world);

  bool is_panning() const { return pan_active_; }
  bool viewport_known() const { return viewport_known_; }
  ImVec2 viewport_size() const { return viewport_size_; }

  /// After keyboard map navigation: do not let residual hover-follow replace
  /// the keyboard choice until the mouse moves. Hover does not change the
  /// edited map; this still guards that choice if follow is reintroduced.
  void SuspendHoverFollowUntilMouseMoves();

  // ===========================================================================
  // Blockset Selector Synchronization
  // ===========================================================================

  /// @brief Scroll the blockset (tile16 selector) to show the currently
  /// selected tile16.
  void ScrollBlocksetCanvasToCurrentTile();

  /// @brief Push current tile count and selection into the blockset widget.
  void UpdateBlocksetSelectorState();

  // ===========================================================================
  // Background Pre-loading
  // ===========================================================================

  /// @brief Queue the 4-connected neighbors of @p center_map for lazy build.
  void QueueAdjacentMapsForPreload(int center_map);

  /// @brief Process one map from the preload queue (call once per frame).
  void ProcessPreloadQueue();

 private:
  CanvasNavigationContext ctx_;
  CanvasNavigationCallbacks callbacks_;

  // Map under the cursor: the hover-tracked map, else the canvas position.
  std::optional<int> MapUnderCursor() const;
  void DrawSelectedMapOutline(const OverworldCanvasLayout& layout) const;

  // Left press owned by this canvas (see MapClickInput::left_press_owned):
  // ImGuiIO::MouseClickedTime of that press and the map it landed on.
  double left_press_time_ = -1.0;
  std::optional<int> left_press_map_;

  // Hover debounce state
  int last_hovered_map_ = -1;
  float hover_time_ = 0.0f;
  static constexpr float kHoverBuildDelay = 0.15f;

  // Background pre-loading state
  std::vector<int> preload_queue_;
  static constexpr float kPreloadStartDelay = 0.3f;

  // Multiply the scale by kOverworldWheelZoomFactor^steps about a
  // viewport-local anchor. Toolbar and keyboard zoom pass the button factor
  // through ApplyZoomSteps instead.
  void ZoomBySteps(int steps, ImVec2 anchor);
  void ApplyZoomSteps(int steps, float factor, ImVec2 anchor);
  void SetScaleAboutAnchor(float new_scale, ImVec2 anchor);
  ImVec2 ClampScroll(ImVec2 scroll) const;
  ImVec2 ContentSize() const;

  // Viewport state recorded by EndCanvasViewport (previous frame).
  ImVec2 viewport_min_{0.0f, 0.0f};
  ImVec2 viewport_size_{0.0f, 0.0f};
  ImVec2 last_scroll_{0.0f, 0.0f};
  bool canvas_item_hovered_ = false;
  bool canvas_window_hovered_ = false;
  bool viewport_known_ = false;

  std::optional<ImVec2> hover_follow_suspended_at_;

  // Scroll to apply at the next BeginCanvasViewport.
  std::optional<ImVec2> pending_scroll_;
  std::optional<int> pending_center_map_;
  std::optional<std::pair<int, int>> pending_center_world_tile_;
  std::optional<int> pending_scroll_world_;
  bool pending_zoom_to_fit_ = false;

  // Wheel state
  StickyWheelPan wheel_pan_;
  float zoom_residual_ = 0.0f;
  float zoom_idle_seconds_ = 0.0f;

  // Drag pan: content stays pinned to the point grabbed at mouse-down.
  int pan_button_ = -1;
  bool pan_active_ = false;
  ImVec2 pan_anchor_mouse_{0.0f, 0.0f};
  ImVec2 pan_anchor_scroll_{0.0f, 0.0f};
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CANVAS_NAVIGATION_MANAGER_H
