#ifndef YAZE_APP_EDITOR_DUNGEON_PANELS_OBJECT_TILE_EDITOR_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_PANELS_OBJECT_TILE_EDITOR_PANEL_H_

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/pixel_index_command.h"
#include "app/editor/registry/event_bus.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "rom/rom.h"
#include "zelda3/dungeon/object_tile_editor.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace editor {

struct ObjectTileEditorPanelTestAccess;

/**
 * @brief Panel for editing the tile8 composition of dungeon objects
 *
 * Shows an interactive grid of an object's constituent 8x8 tiles alongside
 * a tile source sheet from the room's graphics buffer. Users can click a
 * cell in the grid, then pick a replacement tile from the source sheet.
 * Tile properties (palette, flip, priority) can be edited per-cell.
 *
 * Standard-object sessions open from the dungeon canvas selection menu.
 * Existing fixed-slot custom assets open from the Custom Assets browser.
 * Custom sessions may add or move tiles anywhere in the 64x64 runtime buffer;
 * standard object shapes stay fixed.
 */
class ObjectTileEditorPanel : public WindowContent {
 public:
  using StandardWritePreflightCallback = std::function<absl::Status(
      const std::vector<std::pair<uint32_t, uint32_t>>&)>;
  using TilesAppliedCallback = std::function<void()>;

  ObjectTileEditorPanel(gfx::IRenderer* renderer, Rom* rom);
  ~ObjectTileEditorPanel() override;

  std::string GetId() const override { return "dungeon.object_tile_editor"; }
  std::string GetDisplayName() const override { return "Edit Object"; }
  std::string GetIcon() const override { return ICON_MD_GRID_ON; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 65; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 550.0f; }
  float GetPreferredHeight() const override { return 500.0f; }

  void Draw(bool* p_open) override;
  void OnClose() override;

  absl::Status OpenForObject(int16_t object_id, int room_id,
                             DungeonRoomStore* rooms);
  absl::Status OpenForObject(int16_t object_id, int room_id,
                             DungeonRoomStore* rooms,
                             const gfx::PaletteGroup& palette_group);
  absl::Status OpenForCustomObject(int16_t object_id, int subtype, int room_id,
                                   DungeonRoomStore* rooms);
  absl::Status OpenForCustomObject(int16_t object_id, int subtype, int room_id,
                                   DungeonRoomStore* rooms,
                                   const gfx::PaletteGroup& palette_group);
  absl::Status OpenForDoor(int room_id, size_t door_index,
                           const zelda3::Room& room);
  absl::Status OpenForDoor(int room_id, size_t door_index,
                           DungeonRoomStore* rooms);
  void Close();
  bool IsOpen() const { return is_open_; }
  bool is_door_session() const { return is_door_session_; }
  int current_room_id() const { return current_room_id_; }
  bool HasPendingTileWrites() const {
    return current_layout_.HasModifications();
  }
  bool HasUnappliedChanges() const {
    return current_layout_.HasModifications() || HasArtDraft();
  }

  enum class EditMode {
    kTileComposition = 0,
    kCompositePixelPaint = 1,
    kPlanArt = 2,
  };

  enum class CompositePaintTool {
    kPencil = 0,
    kEraser = 1,
    kEyedropper = 2,
    kFill = 3,
  };

  struct CompositePixelMapping {
    size_t cell_index = 0;
    size_t target_index = 0;
    uint16_t sheet_id = 0;
    uint16_t tile_index = 0;
    int cell_x = 0;
    int cell_y = 0;
    int src_x = 0;
    int src_y = 0;
    uint16_t sheet_offset = 0;
    bool hflip = false;
    bool vflip = false;
  };

  // Pure coordinate resolver: maps composite canvas pixel (px, py) through any
  // matching pattern cell (handling H/V flips) to its physical sheet offset.
  static std::optional<CompositePixelMapping> ResolveCompositePixel(
      const GraphicsEditContext& context, int px, int py);

  EditMode edit_mode() const { return edit_mode_; }
  void SetEditMode(EditMode mode) { edit_mode_ = mode; }
  CompositePaintTool composite_tool() const { return composite_tool_; }
  void SetCompositeTool(CompositePaintTool tool) { composite_tool_ = tool; }
  int paint_bpp() const { return paint_bpp_; }
  void SetPaintBpp(int bpp) {
    paint_bpp_ = (bpp == 4) ? 4 : 3;
    const uint8_t max_idx = paint_bpp_ == 4 ? 15 : 7;
    if (paint_color_index_ > max_idx) {
      paint_color_index_ = max_idx;
    }
  }
  uint8_t paint_color_index() const { return paint_color_index_; }
  void SetPaintColorIndex(uint8_t color_index) {
    const uint8_t max_idx = paint_bpp_ == 4 ? 15 : 7;
    paint_color_index_ = std::min(color_index, max_idx);
  }
  UndoManager& paint_undo_manager() { return paint_undo_manager_; }
  const std::optional<GraphicsEditContext>& composite_context() const {
    return composite_context_;
  }

  void SetCurrentPaletteGroup(const gfx::PaletteGroup& group);
  void SetCurrentPaletteGroupForRoom(int room_id,
                                     const gfx::PaletteGroup& group);

  void SetStandardWritePreflightCallback(
      StandardWritePreflightCallback callback) {
    standard_write_preflight_ = std::move(callback);
  }

  void SetTilesAppliedCallback(TilesAppliedCallback callback) {
    on_tiles_applied_ = std::move(callback);
  }

  void SetGraphicsSaveOwner(std::function<GraphicsEditorState*()> resolve) {
    graphics_save_owner_ = std::move(resolve);
  }

  bool IsEditingCustomObject() const { return current_layout_.is_custom; }

  // Seed the open standard-object layout with the tile words of another
  // object in the same shape class. Changes stay pending until Apply; Revert
  // discards them.
  absl::StatusOr<zelda3::ObjectTileLayoutCopyResult> CopyLayoutFromObject(
      int16_t source_object_id);

 private:
  struct ObjectArt;
  bool HasArtDraft() const;
  void DrawObjectArt();
  enum class ActionStatusTone {
    kNone,
    kWarning,
    kSuccess,
    kError,
  };

  void ClearRenderedBitmaps();
  void ClearActionStatus();
  void SetActionStatus(ActionStatusTone tone, std::string message);
  void ResetTransientState();
  std::string BuildWindowTitle() const;
  const zelda3::Room* GetActiveRoom() const;
  zelda3::Room* GetMutableActiveRoom();
  bool EnsureCompositeContext();
  void DrawCompositePixelPaint();
  void DrawCompositePaletteStrip(const GraphicsEditContext& ctx);
  void DrawCompositeCanvas(const GraphicsEditContext& ctx);
  void DrawReferenceOverlayControls();
  void RenderCompositePaintBitmap(const GraphicsEditContext& ctx);
  absl::Status ResolveLiveObjectEditContext(
      const std::array<uint8_t, 16>& expected_blocks,
      const std::vector<zelda3::ObjectTileLayout::Cell>& expected_cells,
      const zelda3::GameData* expected_owner,
      const GraphicsEditContext& snapshot, GraphicsEditContext& out) const;
  std::string BuildWallProfileRequestText() const;
  std::string BuildSourceImpactSummary() const;
  absl::Status CommitCompositePixelEdit(
      const std::vector<PixelIndexTarget>& targets,
      const std::map<uint16_t, std::vector<uint8_t>>& after_sheets,
      std::string description);
  absl::Status ApplyCompositeFloodFill(const GraphicsEditContext& ctx,
                                       int start_px, int start_py,
                                       uint8_t replacement_color);
  void SyncPaintStateWithRoom(const zelda3::Room& room);
  bool CanSavePaint(const GraphicsEditContext& ctx);
  std::string PaintRestriction(const GraphicsEditContext& ctx) const;
  void DrawPixelProposal(const GraphicsEditContext& ctx,
                         const std::string& reason);
  void RefreshLoadedRoomsAfterSheetMutation();
  void HandleCompositeDragDrops(const GraphicsEditContext& ctx);
  void HandleTileGridSheetDrop();
  void BeginCompositeStroke(const GraphicsEditContext& ctx);
  void PaintCompositeStrokePixel(const GraphicsEditContext& ctx, int px, int py,
                                 uint8_t color);
  void EndCompositeStroke();
  void SelectFirstCellIfAvailable();
  absl::Status AddFirstTileToEmptyCustomLayout();
  absl::Status AddCustomTileAt(int rel_x, int rel_y);
  absl::Status AppendCustomCell(int rel_x, int rel_y, gfx::TileInfo tile_info);
  // Refuses occupied targets; tiles are never swapped or overwritten.
  absl::Status MoveSelectedCustomTileTo(int rel_x, int rel_y);
  // Custom consumer fingerprints exclude draft geometry, so a structural draft
  // change must not inherit a confirmation given for the previous draft.
  void DiscardSourceImpactConfirmation();
  void SnapshotCustomBaseline();
  void RevertCurrentLayout();
  struct SourceImpactSnapshot {
    int consumer_count = 0;
    uint64_t fingerprint = 0;
    std::string summary;

    bool operator==(const SourceImpactSnapshot& other) const {
      return consumer_count == other.consumer_count &&
             fingerprint == other.fingerprint;
    }
  };
  absl::StatusOr<SourceImpactSnapshot> AnalyzeSourceImpactSnapshot() const;
  absl::StatusOr<int> GetSharedTileDataUsageCount() const;
  absl::StatusOr<int> GetDisplayedSharedTileDataUsageCount();
  absl::StatusOr<bool> HasSharedTileDataConflict() const;
  uint64_t BuildSourceImpactProvenanceFingerprint() const;
  bool HasRenderableRoomContext() const;
  void RefreshRenderedViewsFromCurrentRoom();

  void DrawTileGrid();
  void DrawTileGridCanvas();
  void DrawCustomTileAdder();
  void DrawSourceSheet();
  void DrawTileProperties();
  void DrawActionBar(bool* p_open);
  void DrawCopyLayoutButton();
  void HandleKeyboardShortcuts(bool* p_open);
  void RequestSafeWindowClose(bool* p_open);

  void RenderObjectPreview();
  void RenderTile8Atlas();
  void SyncSourceSelectionFromSelectedCell();
  void SyncSourceAttributesFromSelectedCell();
  absl::Status WriteBackCurrentLayout();

  // Apply: write back, re-render room, reset modified flags.
  // If confirm_shared is true and tile data is shared, opens confirmation modal
  // instead of applying immediately.
  void ApplyChanges(bool confirm_shared = true);

  // State
  friend struct ObjectTileEditorPanelTestAccess;
  friend class AuthoringSaveWorkflowTestPeer;
  std::unique_ptr<zelda3::ObjectTileEditor> tile_editor_;
  zelda3::ObjectTileLayout current_layout_;
  int selected_cell_index_ = -1;
  int selected_source_tile_ = -1;
  int source_palette_ = 2;
  uint16_t source_attributes_ = 0;

  // Oracle custom objects draw into a 64x64-tile dungeon buffer.
  static constexpr int kCustomObjectBufferTiles = 64;
  int add_tile_x_ = 0;
  int add_tile_y_ = 0;

  // Last opened or published custom layout. Revert restores it exactly,
  // including removal of tiles added since then.
  struct CustomLayoutBaseline {
    std::vector<zelda3::ObjectTileLayout::Cell> cells;
    int bounds_width = 0;
    int bounds_height = 0;
  };
  std::optional<CustomLayoutBaseline> custom_baseline_;

  // Canvases
  gui::Canvas tile_grid_canvas_{"##ObjTileGrid", ImVec2(256, 256)};
  gui::Canvas source_sheet_canvas_{"##ObjTileSource", ImVec2(256, 512)};

  // Bitmaps
  gfx::Bitmap object_preview_bmp_;
  gfx::Bitmap tile8_atlas_bmp_;
  gfx::Bitmap composite_paint_bmp_;
  bool preview_dirty_ = true;
  bool atlas_dirty_ = true;
  bool composite_dirty_ = true;
  uint64_t room_graphics_revision_ = 0;

  // Door & Composite Pixel Paint state
  bool is_door_session_ = false;
  size_t current_door_index_ = 0;
  std::optional<zelda3::Room::Door> current_door_;
  const zelda3::Room* active_door_room_ = nullptr;
  EditMode edit_mode_ = EditMode::kTileComposition;
  CompositePaintTool composite_tool_ = CompositePaintTool::kPencil;
  float composite_zoom_ = 8.0f;
  int paint_bpp_ = 3;
  uint8_t paint_color_index_ = 1;
  size_t active_paint_target_ = 0;
  std::optional<GraphicsEditContext> composite_context_;
  GraphicsEditorState paint_gfx_state_;
  std::function<GraphicsEditorState*()> graphics_save_owner_;
  UndoManager paint_undo_manager_;
  bool stroke_active_ = false;
  std::pair<int, int> last_paint_pixel_{-1, -1};
  std::map<std::pair<uint16_t, uint16_t>, uint64_t> stroke_masks_;
  std::map<uint16_t, std::vector<uint8_t>> stroke_working_sheets_;
  std::map<uint16_t, std::vector<uint8_t>> pre_stroke_room_overrides_;
  EventBus::HandlerId door_event_sub_id_ = 0;

  // Shared tile data confirmation
  bool show_shared_confirm_ = false;
  int shared_object_count_ = 0;
  std::optional<SourceImpactSnapshot> pending_shared_confirmation_;
  int shared_tile_data_usage_override_ = -1;  // Test seam; production keeps -1.
  struct SourceImpactDisplayCacheKey {
    int16_t object_id = -1;
    uint64_t provenance_fingerprint = 0;
    uint64_t rom_revision = 0;

    bool operator==(const SourceImpactDisplayCacheKey&) const = default;
  };
  std::optional<SourceImpactDisplayCacheKey> source_impact_display_cache_key_;
  std::optional<absl::StatusOr<int>> source_impact_display_cache_result_;
  std::string source_impact_display_cache_summary_;
  ActionStatusTone action_status_tone_ = ActionStatusTone::kNone;
  std::string action_status_message_;

  StandardWritePreflightCallback standard_write_preflight_;
  TilesAppliedCallback on_tiles_applied_;

  // Context
  gfx::IRenderer* renderer_;
  Rom* rom_;
  int current_room_id_ = -1;
  int16_t current_object_id_ = -1;
  DungeonRoomStore* rooms_ = nullptr;
  gfx::PaletteGroup current_palette_group_;
  bool is_open_ = false;
  std::unique_ptr<ObjectArt> art_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_PANELS_OBJECT_TILE_EDITOR_PANEL_H_
