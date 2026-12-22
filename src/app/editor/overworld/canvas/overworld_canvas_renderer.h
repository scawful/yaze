#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_CANVAS_RENDERER_H
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_CANVAS_RENDERER_H

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/types/span.h"
#include "app/editor/annotation/annotation_canvas_tool.h"
#include "app/editor/overworld/tile16/tile16_slot_index.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas_types.h"
#include "app/gui/layout/adaptive_sheet_layout.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_event_overlay.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/tile16_usage_index.h"

namespace yaze {
namespace editor {

class OverworldCanvasLayout;
class OverworldEditor;

/// Why pasting `count` copied Tile16 definitions at `dest` is blocked, or an
/// empty string when it is allowed. Paste writes IDs dest..dest+count-1, so
/// more than one definition needs the grid in Tile ID order.
std::string Tile16RangePasteBlocker(int count, int dest, bool has_display_order,
                                    bool project_terrain);

void DrawSheetScaleControl(const char* id, gui::AdaptiveSheetScaleMode* mode);

/// Area graphics grid: one cell per 8x8 tile, 16 per row, so a cell index is
/// the Tile8 ID that Tile16 definitions use.
gui::TileSelectorWidget::Config AreaGraphicsSelectorConfig();

/// Collision type name for a Tile8, or why it has none. An empty table means
/// this map or ROM layout has no collision data to read.
std::string Tile8CollisionLabel(int tile8_id, absl::Span<const uint8_t> types);

/**
 * @class OverworldCanvasRenderer
 * @brief Handles all canvas drawing and panel rendering for the overworld
 * editor.
 *
 * Extracted from OverworldEditor to separate rendering concerns from editing
 * logic. This class handles:
 * - Main overworld canvas drawing (map bitmaps, entities, tile edits)
 * - Panel rendering (tile16 selector, tile8 selector, area graphics, etc.)
 * - Properties panel rendering
 *
 * All state is accessed through a pointer to the owning OverworldEditor.
 * The renderer is declared as a friend class of OverworldEditor for direct
 * member access.
 */
class OverworldCanvasRenderer {
 public:
  explicit OverworldCanvasRenderer(OverworldEditor* editor);

  // =========================================================================
  // Main Canvas Drawing
  // =========================================================================

  /// @brief Draw the main overworld canvas with toolbar, maps, and entities.
  /// This is the primary entry point called from the OverworldCanvasPanel.
  void DrawOverworldCanvas(bool show_tools = true);

  // =========================================================================
  // Panel Drawing Methods
  // =========================================================================

  /// @brief Draw the tile16 selector panel
  absl::Status DrawTile16Selector();
  void DrawSubscreenTileHighlights();

  /// @brief Draw the tile8 selector panel (graphics bin)
  void DrawTile8Selector();

  /// @brief Draw the area graphics panel
  absl::Status DrawAreaGraphics();

  /// @brief Draw the v3 settings panel
  void DrawV3Settings();

  /// @brief Draw the map properties panel (sidebar-based)
  void DrawMapProperties();

  /// @brief Draw the overworld properties grid (debug/info view)
  void DrawOverworldProperties();

  const std::vector<int>& tile16_usage_counts() const {
    return tile16_usage_counts_;
  }
  // Forces the next selector draw to rebuild its display order.
  void MarkTile16SelectorOrderDirty() { tile16_order_dirty_ = true; }
  void ClearTile16UnusedVisibilityFilter() {
    if (tile16_hide_unused_ || tile16_only_unused_) {
      tile16_hide_unused_ = false;
      tile16_only_unused_ = false;
      tile16_order_dirty_ = true;
    }
  }
  int tile16_usage_count(int tile_id) const {
    if (tile_id >= 0 &&
        tile_id < static_cast<int>(tile16_usage_counts_.size())) {
      return tile16_usage_counts_[tile_id];
    }
    return 0;
  }
  std::string Tile16ScopeLabel() const;

  void CancelEntityDrag() {
    entity_drag_origin_.reset();
    entity_drag_position_.reset();
    entity_drag_entrance_.reset();
    entity_drag_exit_.reset();
    entity_drag_world_ = 0;
    entity_drag_moved_ = false;
    split_entity_drag_pane_.reset();
  }

  // Drops an in-flight drag when mode/tool changes away from MOUSE or the
  // button releases outside HandleEntityDragInteraction.
  void AbortStuckEntityDrag();

  // Retires and clears cached subscreen overlay textures so the next frame
  // rebuilds them against updated palettes or ROM map data.
  void InvalidateOverlayLayers();

  // Retires and clears cached Tile16 event overlay textures.
  void InvalidateEventOverlayLayers();

  void ResetSplitGestureRouting() {
    split_tile_gesture_pane_.reset();
    split_entity_drag_pane_.reset();
  }

  // The Annotate tool and annotation layer of the map canvas.
  AnnotationCanvasTool& annotation_tool() { return annotation_tool_; }
  const AnnotationCanvasTool& annotation_tool() const {
    return annotation_tool_;
  }
  // The map the Annotate tool draws on, or -1 before the first frame.
  int annotation_map() const { return annotation_map_; }

  void SetShowTileHoverTooltips(bool show);
  bool show_tile_hover_tooltips() const { return show_tile_hover_tooltips_; }

  bool player_overlap_enabled() const { return player_overlap_.active; }
  bool CanTogglePlayerOverlap() const;
  void SetPlayerOverlapEnabled(bool enabled);
  void TogglePlayerOverlap() {
    SetPlayerOverlapEnabled(!player_overlap_.active);
  }

 private:
  struct PlayerOverlapState {
    bool active = false;
    bool minish = false;
    bool tint_covered = true;
    bool pinned = false;
    int map_id = -1;
    int x = 0;
    int y = 0;
    int anchor_parent = -1;
    int anchor_tile_x = 0;
    int anchor_tile_y = 0;

    void ResetProbe() {
      map_id = -1;
      pinned = false;
      anchor_parent = -1;
    }

    void Deactivate() {
      active = false;
      ResetProbe();
    }
  };

  // Annotation layer (overworld_canvas_annotations.cc). Annotations are kept
  // in the project's annotations.json and never touch map data.
  void SyncAnnotationTarget();
  void DrawAnnotationControls();
  void DrawPlayerOverlapModeStrip();
  void DrawPlayerOverlap(const gui::CanvasRuntime& canvas,
                         const OverworldCanvasLayout& layout);
  PlayerOverlapState player_overlap_;
  // Draws every displayed map's marks and, while annotating, handles the
  // pointer. Returns true while the tool owns canvas input.
  bool DrawAnnotationLayer(const gui::CanvasRuntime& canvas_rt,
                           const OverworldCanvasLayout& layout,
                           bool allow_input = true);

  // =========================================================================
  // Internal Canvas Drawing Helpers
  // =========================================================================

  bool PrepareContextMenuForCanvas(const ImVec2& screen_position,
                                   gui::Canvas& canvas,
                                   const class OverworldCanvasLayout& layout,
                                   int world);
  bool PrepareContextMenuForPane(const ImVec2& screen_position, int pane_index);
  void DrawSplitOverworldCanvas();
  void DrawSplitPane(int pane_index, const ImVec2& pane_size,
                     bool* out_hovered_entity_valid,
                     zelda3::GameEntity** out_hovered_entity);
  bool HandleEntityDragInteraction(const gui::CanvasRuntime& canvas_rt,
                                   const class OverworldCanvasLayout& layout,
                                   int active_world, bool unified_layout);

  /// @brief Render overworld map bitmaps for the active canvas layout.
  void DrawOverworldMaps();
  void DrawOverworldMapsForCanvas(gui::Canvas& canvas,
                                  const class OverworldCanvasLayout& layout,
                                  int active_world);
  void DrawUnifiedBlockChrome(const gui::CanvasRuntime& canvas_rt,
                              const class OverworldCanvasLayout& layout);
  /// Tints every placement of the current Tile16 on the visible maps.
  void DrawTile16PlacementHighlights();
  void DrawTile16PlacementHighlightsForCanvas(
      const gui::Canvas& canvas, const class OverworldCanvasLayout& layout,
      int active_world);
  void DrawMapWithAreaLayers(int map_index, int map_x, int map_y, float scale);
  void DrawMapWithAreaLayersOnCanvas(gui::Canvas& canvas, int map_index,
                                     int map_x, int map_y, float scale);
  void DrawEntityHoverTooltipForCanvas(const gui::Canvas& canvas);

  std::optional<int> split_tile_gesture_pane_;
  std::optional<int> split_entity_drag_pane_;

  // Subscreen overlay layer per map (sky, fog, lava, canopy, rain), built in
  // the map's palette and refreshed when the map's pixels change.
  struct OverlayLayer {
    gfx::Bitmap bitmap;
    uint64_t bitmap_serial = 0;
    int graphics_source = -1;
    uint64_t source_serial = 0;
    bool additive = false;
    uint16_t overlay_id = 0x00FF;
    bool background = false;
    bool has_overlay = false;
  };
  OverlayLayer* EnsureOverlayLayer(int map_index);
  std::unordered_map<int, OverlayLayer> overlay_layers_;

  struct EventOverlayLayer {
    gfx::Bitmap bitmap;
    uint64_t bitmap_serial = 0;
    std::vector<zelda3::EventOverlayTile> tiles;
  };
  std::unordered_map<int, EventOverlayLayer> event_overlay_layers_;
  void DrawEventOverlayLayerForMap(gui::Canvas& canvas, int map_index,
                                   int map_x, int map_y, float scale);
  void DrawEventOverlayModeStrip();
  bool PrepareContextMenu(const ImVec2& screen_position);
  /// In an entity mode only that entity type responds to hover/drag/menu.
  void FilterHoveredEntityByMode();
  void DrawEntityHoverTooltip();

  enum class Tile16UsageScope { kAllMaps, kCurrentWorld, kCurrentArea, kArea };
  void DrawTile16ViewControls();
  void DrawTile16AreaPicker();
  gfx::Bitmap* ResolveTile16SelectorAtlas(bool* out_ready,
                                          bool* out_using_scope_preview);
  std::vector<int> Tile16ScopeMaps() const;
  /// Recounts placements at most twice a second, and never while the mouse is
  /// down or over the grid, so tiles don't move under the cursor.
  void RefreshTile16Order(bool grid_hovered);
  /// Shows every tile in ID order and forces a recount on the next refresh.
  void ResetTile16Order();

  // Contiguous Tile16 IDs for definition copy/paste. The anchor is the painting
  // brush; Shift+click moves the extent.
  struct Tile16SelectorRange {
    int anchor = -1;
    int extent = -1;
    bool active() const { return anchor >= 0 && extent >= 0; }
    int first() const { return std::min(anchor, extent); }
    int last() const { return std::max(anchor, extent); }
    int count() const { return active() ? last() - first() + 1 : 0; }
    bool Contains(int id) const {
      return active() && id >= first() && id <= last();
    }
  };
  /// Returns true when the click only changed the range, so the brush stays.
  bool IsTile16IdOrder() const;
  bool HandleTile16RangeClick(int tile_id, bool right_click);
  void DrawTile16RangeStatus();
  void DrawTile16RangeOverlay();
  void AddTile16DefinitionMenuItems();

  /// Draws `sheet` as a Tile8 grid in a scrolling child `grid_height` tall
  /// (0 fills the panel) and shows the selected tile's collision type.
  void DrawAreaGraphicsSheet(gfx::Bitmap& sheet, float grid_height);

  // =========================================================================
  // Data
  // =========================================================================

  OverworldEditor* editor_;  ///< Non-owning pointer to the parent editor
  AnnotationCanvasTool annotation_tool_;
  int annotation_map_ = -1;
  int last_editor_map_ = -1;
  std::optional<ImVec2> entity_drag_origin_;
  std::optional<ImVec2> entity_drag_position_;
  // Full row before a canvas drag, so release can commit one Undo action.
  std::optional<zelda3::OverworldEntrance> entity_drag_entrance_;
  std::optional<zelda3::OverworldExit> entity_drag_exit_;
  int entity_drag_world_ = 0;
  bool entity_drag_moved_ = false;
  gui::AdaptiveSheetScaleMode tile16_scale_mode_ =
      gui::AdaptiveSheetScaleMode::kFit;
  gui::AdaptiveSheetScaleMode tile8_scale_mode_ =
      gui::AdaptiveSheetScaleMode::kFit;
  gui::AdaptiveSheetScaleMode area_graphics_scale_mode_ =
      gui::AdaptiveSheetScaleMode::kFit;
  std::unique_ptr<gui::TileSelectorWidget> area_graphics_selector_;
  // Collision types for the current map's Tile8s; empty when unavailable.
  std::vector<uint8_t> area_tile8_types_;
  bool tile8_mapped_only_ = false;

  zelda3::Tile16SortMode tile16_sort_ = zelda3::Tile16SortMode::kUsage;
  Tile16UsageScope tile16_scope_ = Tile16UsageScope::kAllMaps;
  int tile16_scope_area_ = 0;
  bool tile16_hide_unused_ = false;
  bool tile16_only_unused_ = false;
  bool highlight_tile16_uses_ = false;
  bool show_tile_hover_tooltips_ = false;
  std::unordered_map<int, uint64_t> area_graphics_hashes_;
  bool tile16_order_dirty_ = true;
  bool tile16_grid_hovered_ = false;
  Tile16SelectorRange tile16_range_;
  double tile16_last_count_time_ = -1.0;
  // Scope inputs the cached counts were built for.
  int tile16_counted_world_ = -1;
  int tile16_counted_parent_ = -1;
  int tile16_counted_map_ = -1;
  Tile16UsageFilter tile16_counted_filter_ = Tile16UsageFilter::kAll;
  uint64_t tile16_counted_usage_generation_ = 0;
  std::vector<int> tile16_usage_counts_;
  gfx::Bitmap tile16_scope_preview_atlas_;
  int tile16_scope_preview_map_ = -1;
  uint64_t tile16_scope_preview_serial_ = 0;
  char tile16_area_search_[64] = {};
  int area_size_map_index_ = -1;
  int last_map_area_size_ = 0;
  int selected_area_size_ = 0;
  bool properties_initialized_ = false;
  bool show_gfx_group_editor_ = false;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_CANVAS_RENDERER_H
