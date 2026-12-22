#ifndef YAZE_APP_EDITOR_OVERWORLD_PAINTING_TILE_PAINTING_MANAGER_H
#define YAZE_APP_EDITOR_OVERWORLD_PAINTING_TILE_PAINTING_MANAGER_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/painting/tile_brush.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gui/canvas/canvas.h"
#include "core/guarded_tile_cell.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"

namespace yaze {
namespace editor {

/// @brief Shared state for the tile painting system.
///
/// All pointers are non-owning references into OverworldEditor members.
struct TilePaintingDependencies {
  gui::Canvas* ow_map_canvas = nullptr;
  zelda3::Overworld* overworld = nullptr;
  std::array<gfx::Bitmap, zelda3::kExpandedMapCount>* maps_bmp = nullptr;
  gfx::Tilemap* tile16_blockset = nullptr;
  int* current_tile16 = nullptr;
  std::vector<int>* selected_tile16_ids = nullptr;
  int* current_map = nullptr;
  int* current_world = nullptr;
  EditingMode* current_mode = nullptr;
  EntityEditMode* entity_edit_mode = nullptr;
  Rom* rom = nullptr;
};

/// @brief Callbacks for undo integration and map refresh.
struct TilePaintingCallbacks {
  std::function<void(int map_id, int world, int x, int y, int old_tile_id)>
      create_undo_point;
  std::function<void()> finalize_paint_operation;
  /// Optional hook invoked when an active paint stroke is cancelled via Esc or
  /// right-click so hosts can discard any unfinalized undo batch.
  std::function<void()> cancel_paint_operation;
  std::function<void(int map_index)> refresh_overworld_map_on_demand;
  std::function<void()> scroll_blockset_to_current_tile;
  /// When set, eyedropper routes here (guarded `RequestTileSwitch` path).
  std::function<void(int tile_id)> request_tile16_selection;
  /// Map under the paste anchor. The editor routes this through
  /// `SelectMapForEditing`, which honors a pin and refreshes the Tile16
  /// selector palette. Absent callback keeps the direct `current_map` write.
  std::function<void(int map_id)> select_map_for_editing;
  // Optional project terrain adapter. Coordinates are world Tile16 cells;
  // project destinations never enter the legacy ROM/bitmap write path.
  std::function<bool(int world, int x, int y)> is_project_tile;
  std::function<absl::StatusOr<uint16_t>(int world, int x, int y)>
      read_project_tile;
  std::function<absl::Status(const TileBrush&, int x, int y, int width,
                             int height, bool finalize)>
      paint_project_pattern;
  std::function<void()> finalize_project_paint;
  std::function<void()> cancel_project_paint;
  std::function<const gfx::Bitmap*(int map_id)> project_tile_atlas;
  std::function<int(int world)> allocated_rows;
  std::function<OverworldCanvasLayout()> canvas_layout;
  /// Reports informational feedback (e.g., "No map under cursor" on Unified
  /// gutter / empty-quadrant paste or stamp).
  std::function<void(const std::string& message, ToastType type)> show_toast;
  /// Optional host hooks so brush/fill shortcuts go through the same mode
  /// switch path as toolbar buttons.
  std::function<void(EditingMode mode)> set_editing_mode;
  std::function<void()> cancel_entity_drag;
  std::function<void()> stop_annotations;
  std::function<void()> sync_split_canvas_settings;

  // Separate Tile16 Event Overlay editing/eyedropper hooks.
  std::function<bool()> is_event_overlay_edit_mode;
  std::function<bool()> is_event_overlay_preview_enabled;
  std::function<bool()> is_event_overlay_erase_tool;
  std::function<absl::Status(int world, int x, int y, uint16_t tile_id)>
      paint_event_overlay_tile;
  std::function<absl::Status(int world, int x, int y)> erase_event_overlay_tile;
  std::function<void()> finalize_event_overlay_edit;
  std::function<std::optional<uint16_t>(int world, int x, int y)>
      lookup_event_overlay_tile;
};

/// A guarded cell on a named ROM map, for stencils that span several maps.
struct GuardedMapCell {
  int map_id = 0;
  GuardedTileCell cell;
};

/// Screen-space frame for drawing over one ROM map: `origin` is the map's
/// top-left pixel on screen and `scale` converts map pixels to screen pixels.
/// `draw` is clipped to the canvas between PushMapOverlayClip and PopClipRect.
struct MapOverlayFrame {
  ImVec2 origin;
  float scale = 1.0f;
  ImDrawList* draw = nullptr;
  ImVec2 clip_min;
  ImVec2 clip_max;
};

/// One map-local cell of a read-only overlay drawn over the canvas (a live
/// proposal ghost). `draw_tile` draws `tile` with the map's own graphics;
/// zero colors skip the fill or outline.
struct GhostCell {
  int x = 0;
  int y = 0;
  uint16_t tile = 0;
  bool draw_tile = false;
  uint32_t fill_color = 0;     // ImU32
  uint32_t outline_color = 0;  // ImU32
};

/// @brief Manages tile painting, fill, selection, and eyedropper operations.
///
/// Owns captured brush contents and canvas gestures. All destinations use
/// world Tile16 coordinates; callbacks publish undo and refresh affected maps.
class TilePaintingManager {
 public:
  TilePaintingManager(const TilePaintingDependencies& deps,
                      const TilePaintingCallbacks& callbacks);

  /// Retarget the active canvas/world/map pointers (used in Split View to
  /// route hover preview, painting, selection, and paste to the active pane).
  void SetTargetContext(gui::Canvas* canvas, int* current_world,
                        int* current_map, bool transfer_selection = true);

  bool HasPendingDestinationStamp() const {
    return pending_stamp_map_.has_value();
  }
  bool HasActiveGesture() const {
    return paint_gesture_owned_ || erase_gesture_owned_ ||
           selection_gesture_owned_;
  }
  gui::Canvas* active_canvas() const { return deps_.ow_map_canvas; }

  /// @brief Main entry point: check for tile edits (paint, fill, stamp).
  void CheckForOverworldEdits();

  /// Roll back a held destination stamp and finish other painting before
  /// another tool owns the canvas. Releases
  /// may occur while that tool handles input, so discard gesture ownership
  /// without discarding an already captured tile brush.
  void SuspendCanvasGestures();

  /// Abort any active paint/drag-fill/marquee gesture cleanly, rolling back
  /// partial tile mutations from the in-progress stroke without finalizing it.
  /// Returns true if an active gesture was cancelled.
  bool CancelActiveGesture();

  static constexpr float kDefaultDragHysteresisPx = 4.0f;
  float drag_hysteresis_px() const { return drag_hysteresis_px_; }
  void SetDragHysteresis(float pixels);
  bool is_paint_drag_engaged() const { return paint_drag_engaged_; }

  /// @brief Draw and create the tile16 IDs that are currently selected.
  void CheckForSelectRectangle();

  /// The captured selection, independent of its source or preview position.
  const TileBrush* selection_brush() const;
  // Per selection, not per payload. Retained across a split-canvas transfer.
  uint64_t selection_id() const { return selection_id_; }
  // Survives a clear so empty -> Scratch stamp -> empty is observable.
  uint64_t last_selection_id() const { return last_selection_id_; }
  void SetSelectionBrush(TileBrush brush);
  void ClearSelectionBrush();

  // ---- Verified brush (formation placement bound to the real cursor) ----
  // A verified brush may only be pasted 1:1 at an anchor whose evaluator
  // verdict is `allowed`, re-evaluated at paste time (`fresh`) and equal to
  // the verdict previewed at that same anchor. Anything else is denied (fail
  // closed). Plain SetSelectionBrush/ClearSelectionBrush drop verified mode, so
  // raw manual painting is always a separate, explicit state.
  enum class VerifiedCellState {
    kSkip = 0,
    kOk,
    kBlocked,
    kBorderOk,
    kBorderBlocked
  };
  struct VerifiedCell {
    int dx = 0;
    int dy = 0;
    VerifiedCellState state = VerifiedCellState::kSkip;
  };
  // The armed brush identifies the user's selection. A destination variant
  // owns its own geometry and cells, which must agree at preview and click.
  struct DestinationBrush {
    TileBrush brush;
    uint64_t page_id = 0;
    uint64_t pattern_id = 0;
    int source = -1;
    int destination = -1;
    bool operator==(const DestinationBrush& other) const {
      return page_id == other.page_id && pattern_id == other.pattern_id &&
             source == other.source && destination == other.destination &&
             brush.width == other.brush.width &&
             brush.height == other.brush.height &&
             brush.tile_ids == other.brush.tile_ids;
    }
  };
  struct VerifiedVerdict {
    bool allowed = false;
    std::string headline;
    std::string first_failure;
    int first_dx = 0;
    int first_dy = 0;
    bool has_first = false;
    std::vector<VerifiedCell> cells;
    uint64_t fingerprint = 0;
    std::optional<DestinationBrush> variant;
  };
  struct TilePosition {
    int x;
    int y;
  };
  using VerifiedEvaluator = std::function<VerifiedVerdict(
      int world, TilePosition anchor, const TileBrush& brush, int width,
      int height, bool fresh)>;
  void SetVerifiedBrush(TileBrush brush, VerifiedEvaluator evaluator,
                        bool by_destination = false);
  bool destination_brush_active() const { return by_destination_; }
  /// Map id owning world-grid tile (gx, gy); nullopt when outside the
  /// displayed world or when the cell is a project (non-ROM) tile.
  std::optional<int> MapIdAtGrid(int world, int gx, int gy) const;
  /// Current Tile16 id at world-grid (gx, gy); nullopt when unreadable.
  std::optional<int> TileAtGrid(int world, int gx, int gy) const;
  bool verified_brush_active() const {
    return static_cast<bool>(verified_eval_);
  }
  const std::string& verified_last_denial() const {
    return verified_last_denial_;
  }
  const std::string& verified_last_headline() const {
    return verified_last_headline_;
  }
  /// Test seam: the guard every paste goes through. nullopt = allowed.
  std::optional<std::string> VerifiedPasteDenialForTest(int world,
                                                        const TileBrush& brush,
                                                        TilePosition anchor,
                                                        int width, int height) {
    return VerifiedPasteDenial(world, brush, anchor, width, height);
  }
  /// Test seam: record the verdict the user would have seen at this anchor.
  void RecordVerifiedPreviewForTest(int world, TilePosition anchor) {
    RecordVerifiedPreview(world, anchor, /*draw=*/false, {0, 0});
  }

  /// Build a validated TileBrush from explicit dimensions and row-major
  /// Tile16 IDs.
  static absl::StatusOr<TileBrush> CreateBrushFromTiles(
      int width, int height, std::vector<int> tile_ids);

  /// Capture a rectangular region of world Tile16 cells into a TileBrush.
  absl::StatusOr<TileBrush> CreateBrushFromWorldRect(int world, int left,
                                                     int top, int width,
                                                     int height) const;

  /// Capture the active canvas selection (`selection_brush()`,
  /// `selected_points()`, or `selected_tiles()`) as a validated TileBrush.
  absl::StatusOr<TileBrush> CreateBrushFromSelection() const;

  /// Resolve the Overworld world index (`0..2`) for the active selection.
  int ActiveSelectionWorld() const;

  enum class BrushDragMode { kFree = 0, kStrideRepeat = 1 };
  enum class DragRepeatAxis { kNone = 0, kHorizontal = 1, kVertical = 2 };

  BrushDragMode brush_drag_mode() const { return brush_drag_mode_; }
  void SetBrushDragMode(BrushDragMode mode);
  bool is_stride_repeat_mode() const {
    return brush_drag_mode_ == BrushDragMode::kStrideRepeat;
  }
  void ToggleBrushDragMode();
  bool is_drag_repeat_active() const { return drag_repeat_.active; }
  DragRepeatAxis drag_repeat_axis() const { return drag_repeat_.axis; }

  /// Paste a validated pattern at the current canvas cursor, using the same
  /// clipping, per-map refresh, and undo path as rectangle painting.
  absl::Status PasteBrush(const TileBrush& brush);
  absl::Status PlaceBrushAt(const TileBrush& brush, int x, int y,
                            std::optional<int> world = std::nullopt);

  /// Write every cell of one ROM map in the displayed world as a single undo
  /// step, or none of them: any cell whose live Tile16 differs from
  /// `expected` refuses the whole stencil. Returns the number of cells changed.
  absl::StatusOr<int> ApplyGuardedCells(
      int map_id, const std::vector<GuardedTileCell>& cells);

  /// The same guard over cells on several ROM maps of one world: all or none,
  /// one undo step. Maps in different worlds are refused.
  absl::StatusOr<int> ApplyGuardedMapCells(
      const std::vector<GuardedMapCell>& cells);

  /// Where one ROM map sits on the canvas this frame, or nullopt when the map
  /// is not displayed (another world in Single view, or a hidden block).
  std::optional<MapOverlayFrame> MapOverlayFrameFor(int map_id) const;

  /// Live Tile16 at a map-local cell of any ROM map (unsaved edits included).
  absl::StatusOr<uint16_t> ReadMapCell(int map_id, int x, int y) const;

  /// Draw a read-only ghost over one ROM map of the displayed world. Tiles use
  /// their own preview textures, so the hover brush preview is unaffected.
  /// Nothing is written; maps outside the displayed world draw nothing.
  void DrawMapCellsGhost(int map_id, const std::vector<GhostCell>& cells,
                         int tile_alpha);

  /// @brief Update bitmap pixels after a single tile paint.
  void RenderUpdatedMapBitmap(const ImVec2& click_position,
                              const std::vector<uint8_t>& tile_data);

  /// @brief Eyedropper: pick the tile16 under the hovered canvas position.
  bool PickTile16FromHoveredCanvas();

  /// @brief Toggle between DRAW_TILE and MOUSE modes.
  void ToggleBrushTool();

  /// @brief Toggle FILL_TILE mode on/off.
  void ActivateFillTool();

  /// Last brush preview piece built for @p map_id: the brush drawn with that
  /// map's own tile16 graphics and palette (tests and diagnostics).
  const gfx::Bitmap& map_brush_preview(int map_id) const {
    return map_brush_previews_.at(map_id);
  }

  // World-grid Tile16 under the canvas cursor (may be outside a valid map).
  TilePosition HoveredTile() const;
  // Drawn by project code, so painting there would not reach the game.
  bool IsProjectTileForWorld(int world, TilePosition position) const;

 private:
  using ChangedMaps = std::array<bool, zelda3::kExpandedMapCount>;
  struct ResolvedCanvasTile {
    int world = 0;
    int map_id = -1;
    TilePosition position{0, 0};
  };
  OverworldCanvasLayout Layout() const;
  std::optional<ResolvedCanvasTile> ResolveCanvasPoint(
      ImVec2 canvas_point) const;
  std::optional<ResolvedCanvasTile> ResolveHoveredCanvasTile() const;
  int AllocatedRowsForWorld(int world) const;
  bool IsValidMapGridPosition(int world, int map_x, int map_y) const;
  bool IsProjectTile(TilePosition position) const;
  absl::StatusOr<uint16_t> ReadWorldTile(int world,
                                         TilePosition position) const;
  absl::StatusOr<uint16_t> ReadTile(TilePosition position) const;
  bool IsValidTileForWorld(int world, TilePosition position) const;
  bool IsValidTile(TilePosition position) const;
  void FinalizePendingPaint();
  std::vector<std::vector<uint16_t>>& WorldTiles() const;
  void CaptureSelection();
  // Draws `brush` at `anchor` with each destination map's own graphics and
  // palette. `mark_selection` also moves the canvas selection rectangle.
  // Returns true if a painted tile was submitted inside the pane clip.
  bool DrawBrushPreview(const TileBrush& brush, TilePosition anchor,
                        bool mark_selection, int alpha,
                        std::optional<int> target_world = std::nullopt,
                        ImVec2 block_origin_px = ImVec2(0.0f, 0.0f));
  // Draws brush cells (only those set in `mask`, when given) using `storage`
  // for per-map preview textures.
  bool DrawBrushPieces(
      const TileBrush& brush, TilePosition anchor, int alpha,
      std::array<gfx::Bitmap, zelda3::kExpandedMapCount>& storage,
      const std::vector<bool>* mask,
      std::optional<int> target_world = std::nullopt,
      ImVec2 block_origin_px = ImVec2(0.0f, 0.0f));
  // Pixels of `tile_id` as `map_id` draws it (its own tile16 blockset);
  // falls back to the shared blockset when that map has none built.
  std::vector<uint8_t> Tile16PixelsForMap(int map_id, int tile_id) const;
  absl::Status PaintPatternForWorld(int world, const TileBrush& brush,
                                    TilePosition anchor, int width, int height,
                                    bool finalize = true);
  absl::Status PaintPattern(const TileBrush& brush, TilePosition anchor,
                            int width, int height, bool finalize = true);
  bool PaintWorldTile(int world, TilePosition position, int tile_id,
                      ChangedMaps& changed_maps, bool provisional = false);
  bool PaintTile(TilePosition position, int tile_id, ChangedMaps& changed_maps);
  void RefreshChangedMaps(const ChangedMaps& changed_maps);
  void RenderMapTile(int map_id, TilePosition position,
                     const std::vector<uint8_t>& tile_data);
  absl::Status PaintEventOverlayPatternForWorld(int world,
                                                const TileBrush& brush,
                                                TilePosition anchor, int width,
                                                int height, bool finalize);
  absl::Status EraseEventOverlayPatternForWorld(int world, TilePosition anchor,
                                                int width, int height,
                                                bool finalize);
  struct DragRepeatState {
    bool active = false;
    int world = 0;
    TilePosition origin{0, 0};
    int brush_width = 0;
    int brush_height = 0;
    DragRepeatAxis axis = DragRepeatAxis::kNone;
    int min_step = 0;
    int max_step = 0;
  };

  void CheckForSelectRectangleInternal(bool draw_brush_preview);
  void ResetDragRepeat();
  TilePosition DragRepeatStepAnchor(int step) const;
  TilePosition DragRepeatPreviewAnchor(TilePosition hovered_anchor) const;
  void BeginDragRepeat(int target_world, const TileBrush& brush,
                       TilePosition anchor);
  void UpdateDragRepeatAndStamp(int target_world, const TileBrush& brush,
                                TilePosition anchor);
  void DrawDragRepeatSpanOverlay(const TileBrush& brush,
                                 ImVec2 block_origin_px) const;
  void NotifyNoMapTarget() const;
  void ApplyModeSwitch(EditingMode next_mode);

  struct StrokeCellSnapshot {
    int world = 0;
    int map_id = 0;
    TilePosition position{0, 0};
    uint16_t original_tile_id = 0;
    std::optional<uint16_t> stamp_tile_id = std::nullopt;
  };

  void RecordStrokeSnapshotIfNeeded(int world, int map_id,
                                    TilePosition position,
                                    uint16_t original_tile_id);

  TilePaintingDependencies deps_;
  TilePaintingCallbacks callbacks_;
  bool paint_gesture_owned_ = false;
  bool erase_gesture_owned_ = false;
  bool single_paint_pending_ = false;
  // Selecting a different world may publish the editor's pending Undo batch.
  // Keep destination stamp navigation with the release that commits it.
  std::optional<int> pending_stamp_map_;
  int pending_stamp_frame_ = -1;
  bool project_paint_pending_ = false;
  bool event_overlay_paint_pending_ = false;
  bool gesture_project_ = false;
  int gesture_world_ = 0;
  EditingMode gesture_mode_ = EditingMode::DRAW_TILE;
  bool selection_gesture_owned_ = false;
  bool suppress_paint_until_release_ = false;
  bool suppress_selection_until_release_ = false;
  float drag_hysteresis_px_ = kDefaultDragHysteresisPx;
  ImVec2 paint_drag_anchor_screen_{0.0f, 0.0f};
  bool paint_drag_engaged_ = false;
  std::vector<StrokeCellSnapshot> active_stroke_snapshots_;
  bool external_brush_active_ = false;
  uint64_t selection_id_ = 0;
  uint64_t last_selection_id_ = 0;
  VerifiedEvaluator verified_eval_;
  bool by_destination_ = false;
  TileBrush verified_brush_;
  std::string verified_last_denial_;
  std::string verified_last_headline_;
  struct VerifiedPreviewRecord {
    bool valid = false;
    int world = -1;
    int x = 0;
    int y = 0;
    uint64_t fingerprint = 0;
    bool allowed = false;
    int frame = -1000;
    std::optional<DestinationBrush> variant;
    const gui::Canvas* canvas = nullptr;
    std::array<float, 9> viewport{};
    std::optional<uint32_t> texture_generation;
    std::array<float, 4> host_clip{};
    gfx::TextureHandle texture = nullptr;
  };
  VerifiedPreviewRecord verified_preview_;
  std::array<float, 9> DestinationViewport(int world) const;
  bool BrushIsVerified(const TileBrush& brush) const;
  std::optional<std::string> VerifiedPasteDenial(int world,
                                                 const TileBrush& brush,
                                                 TilePosition anchor, int width,
                                                 int height);
  void RecordVerifiedPreview(int world, TilePosition anchor, bool draw,
                             ImVec2 block_origin_px);
  BrushDragMode brush_drag_mode_ = BrushDragMode::kFree;
  TileBrush brush_;
  DragRepeatState drag_repeat_;
  std::array<gfx::Bitmap, zelda3::kExpandedMapCount> map_brush_previews_;
  // Separate textures: ImGui draws are deferred, so sharing the hover brush
  // storage would overwrite a ghost texture within the same frame.
  std::unique_ptr<std::array<gfx::Bitmap, zelda3::kExpandedMapCount>>
      ghost_previews_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_PAINTING_TILE_PAINTING_MANAGER_H
