#ifndef YAZE_APP_EDITOR_TILE16EDITOR_H
#define YAZE_APP_EDITOR_TILE16EDITOR_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/overworld/tile16/tile16_edit_session.h"
#include "app/editor/overworld/tile16/tile16_edit_types.h"
#include "app/editor/overworld/tile16/tile16_slot_index.h"
#include "app/editor/palette/palette_editor.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/input.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/notify.h"

namespace yaze {
namespace gui {
struct GfxSubsetDragPayload;
}  // namespace gui
namespace zelda3 {
struct GameData;
class Overworld;
}  // namespace zelda3

namespace editor {

/**
 * @brief ImGui façade for Tile16 editing; domain state lives in Tile16EditSession.
 */
class Tile16Editor : public gfx::GfxContext {
  friend class Tile16OverlayTestPeer;

 public:
  Tile16Editor(Rom* rom, gfx::Tilemap* tile16_blockset)
      : session_(rom, tile16_blockset) {}

  absl::Status Initialize(gfx::Bitmap& tile16_blockset_bmp,
                          gfx::Bitmap& current_gfx_bmp,
                          std::array<uint8_t, 0x200>& all_tiles_types);

  absl::Status Update();
  absl::Status UpdateAsPanel();
  void SetOpenGraphicsForQuadrant(
      std::function<absl::Status(int, int)> callback) {
    open_graphics_for_quadrant_ = std::move(callback);
  }
  // Host services supplied by the overworld editor. Empty until bound.
  struct Services {
    std::function<const Tile16UsageSnapshot&()> usage_snapshot;
    std::function<std::vector<std::pair<int, int>>()> maps_using_current;
    std::function<void(int map_id)> jump_to_map;
    std::function<absl::Status(int tile8_id)> open_tile8_sheet;
    std::function<Tile8SheetSource(int tile8_id)> describe_tile8;
    std::function<absl::Status()> sync_graphics_preview;
    std::function<void(int source_id, int dest_id)> notify_cloned;
    std::function<Tile16UsageFilter()> usage_filter;
    std::function<void(Tile16UsageFilter)> set_usage_filter;
    std::function<absl::Status(int tile_id)> select_tile;
    std::function<std::string()> active_bank_label;
    // The host rechecks protected destinations at commit time. A negative
    // destination requests a fresh search for the first available slot.
    std::function<absl::Status(int source, int destination)> clone_checked;
  };
  void SetServices(Services services) { services_ = std::move(services); }
  void SetHoverDetailProvider(std::function<std::string(int)> provider) {
    blockset_selector_.SetHoverDetailProvider(std::move(provider));
  }
  void SetShowHoverTooltips(bool show) {
    show_hover_tooltips_ = show;
    blockset_selector_.SetShowHoverTooltip(show);
  }
  bool show_hover_tooltips() const { return show_hover_tooltips_; }
  void SetShowStampHoverPreview(bool show) { show_stamp_hover_preview_ = show; }
  bool show_stamp_hover_preview() const { return show_stamp_hover_preview_; }
  absl::Status OpenGraphicsForActiveQuadrant() {
    if (!open_graphics_for_quadrant_) {
      return absl::FailedPreconditionError("Graphics editor is unavailable");
    }
    return open_graphics_for_quadrant_(session_.current_tile16(),
                                       session_.active_quadrant());
  }
  // Main-menu items. The Overworld editor draws the edit actions in the main
  // Edit menu and the view toggles and scratch slots in its own menu.
  bool blockset_loaded() const { return session_.map_blockset_loaded(); }
  void DrawEditMenuItems();
  void DrawOverworldMenuItems();
  void DrawTile16Editor();
  absl::Status UpdateBlockset();
  void DrawScratchSpace();

  absl::Status DrawToCurrentTile16(ImVec2 pos,
                                   const gfx::Bitmap* source_tile = nullptr);
  absl::Status HandleTile16CanvasClick(const ImVec2& tile_position,
                                       bool left_click, bool right_click);
  static ImVec2 Tile16PreviewDisplayPixelToTilePosition(
      const ImVec2& display_position);

  absl::Status UpdateTile16Edit();
  absl::Status LoadTile8() { return session_.LoadTile8(); }
  absl::Status SetCurrentTile(int id) { return session_.SetCurrentTile(id); }
  void RequestTileSwitch(int target_tile_id) {
    session_.RequestTileSwitch(target_tile_id);
  }
  void set_editable_tile16_count(int count) {
    session_.set_editable_tile16_count(count);
    blockset_selector_.SetTileCount(session_.editable_tile16_count());
  }
  int editable_tile16_count() const { return session_.editable_tile16_count(); }

  absl::Status CopyTile16ToClipboard(int tile_id) {
    return session_.CopyTile16ToClipboard(tile_id);
  }
  absl::Status PasteTile16FromClipboard() {
    return session_.PasteTile16FromClipboard();
  }
  absl::Status CopyTile16RangeToClipboard(int first, int count) {
    return session_.CopyTile16RangeToClipboard(first, count);
  }
  absl::Status PasteTile16RangeAt(int dest) {
    return session_.PasteTile16RangeAt(dest);
  }
  absl::Status CloneTile16To(int source_id, int dest_id) {
    return session_.CloneTile16To(source_id, dest_id);
  }
  absl::Status SelectNextUnusedTile16();
  absl::Status StepFilteredTile16(int step);
  Tile16UsageFilter usage_filter() const {
    return services_.usage_filter ? services_.usage_filter()
                                  : local_usage_filter_;
  }
  void SetUsageFilter(Tile16UsageFilter filter) {
    local_usage_filter_ = filter;
    if (services_.set_usage_filter) {
      services_.set_usage_filter(filter);
    }
  }
  void SetWriteGuard(Tile16EditSession::WriteGuard guard) {
    session_.SetWriteGuard(std::move(guard));
  }
  absl::Status CheckWritable(int id) const {
    return session_.CheckWritable(id);
  }
  bool has_tile16_clipboard() const { return session_.has_tile16_clipboard(); }
  absl::Status RebuildPreviewFromCurrentGraphics() {
    return session_.RebuildPreviewFromCurrentGraphics();
  }
  const Tile16DefinitionClipboard& range_clipboard() const {
    return session_.range_clipboard();
  }
  absl::Status SaveTile16ToScratchSpace(int slot) {
    return session_.SaveTile16ToScratchSpace(slot);
  }
  absl::Status LoadTile16FromScratchSpace(int slot) {
    return session_.LoadTile16FromScratchSpace(slot);
  }
  absl::Status ClearScratchSpace(int slot) {
    return session_.ClearScratchSpace(slot);
  }

  absl::Status FlipTile16Horizontal() {
    return session_.FlipTile16Horizontal();
  }
  absl::Status FlipTile16Vertical() { return session_.FlipTile16Vertical(); }
  absl::Status RotateTile16() { return session_.RotateTile16(); }
  absl::Status FillTile16WithTile8(int tile8_id) {
    return session_.FillTile16WithTile8(tile8_id);
  }
  absl::Status ClearTile16() { return session_.ClearTile16(); }

  absl::Status CyclePalette(bool forward = true) {
    return session_.CyclePalette(forward);
  }
  absl::Status ApplyPaletteToAll(uint8_t palette_id) {
    return session_.ApplyPaletteToAll(palette_id);
  }
  absl::Status ApplyPaletteToQuadrant(int quadrant, uint8_t palette_id) {
    return session_.ApplyPaletteToQuadrant(quadrant, palette_id);
  }
  absl::Status PreviewPaletteChange(uint8_t palette_id) {
    return session_.PreviewPaletteChange(palette_id);
  }

  void BindDocument(std::vector<gfx::Tile16>* definitions, UndoManager* history,
                    std::function<void()> before_edit = {}) {
    session_.BindDocument(definitions, history, std::move(before_edit));
  }
  void BindPageOverrides(zelda3::Overworld* overworld,
                         std::function<int()> active_map_provider) {
    session_.BindPageOverrides(overworld, std::move(active_map_provider));
  }
  std::optional<int> ActivePageOverrideMapId() const {
    return session_.ActivePageOverrideMapId();
  }
  std::optional<int> ActivePageOverrideMapIdFor(int tile_id) const {
    return session_.ActivePageOverrideMapIdFor(tile_id);
  }
  void set_tile8_usage_cache_dirty(bool dirty) {
    session_.set_tile8_usage_cache_dirty(dirty);
  }
  absl::Status ReplaceCurrentTile(const gfx::Tile16& data,
                                  uint64_t edit_group = 0) {
    return session_.ReplaceCurrentTile(data, edit_group);
  }
  absl::Status Undo();
  absl::Status Redo();
  // "Undid: <step>" / "Redid: <step>" after the last successful Undo/Redo.
  const std::string& last_history_message() const {
    return last_history_message_;
  }
  const gfx::Tile16& current_tile16_data() const {
    return session_.current_tile16_data();
  }
  absl::StatusOr<std::unique_ptr<UndoAction>> PrepareDefinitionImport(
      const std::vector<Tile16Commit>& definitions,
      std::string description = "Import Tile16 definitions",
      bool route_active_page_overrides = false) {
    return session_.PrepareDefinitionImport(definitions, std::move(description),
                                            route_active_page_overrides);
  }

  void EnableLivePreview(bool enable) { session_.EnableLivePreview(enable); }
  absl::Status UpdateLivePreview() { return session_.UpdateLivePreview(); }

  absl::Status ValidateTile16Data() { return session_.ValidateTile16Data(); }
  bool IsTile16Valid(int tile_id) const {
    return session_.IsTile16Valid(tile_id);
  }

  absl::Status SaveTile16ToROM() { return session_.SaveTile16ToROM(); }
  absl::Status UpdateOverworldTilemap() {
    return session_.UpdateOverworldTilemap();
  }
  absl::Status CommitChangesToBlockset() {
    return session_.CommitChangesToBlockset();
  }
  absl::Status CommitChangesToOverworld() {
    return session_.CommitChangesToOverworld();
  }
  absl::Status DiscardChanges() { return session_.DiscardChanges(); }

  bool has_pending_changes() const { return session_.has_pending_changes(); }
  int pending_changes_count() const { return session_.pending_changes_count(); }
  bool is_tile_modified(int tile_id) const {
    return session_.is_tile_modified(tile_id);
  }
  const gfx::Bitmap* GetPendingTileBitmap(int tile_id) const {
    return session_.GetPendingTileBitmap(tile_id);
  }

  absl::Status CommitAllChanges() { return session_.CommitAllChanges(); }
  void DiscardAllChanges() { session_.DiscardAllChanges(); }
  void DiscardCurrentTileChanges() { session_.DiscardCurrentTileChanges(); }
  void MarkCurrentTileModified() { session_.MarkCurrentTileModified(); }

  absl::Status UpdateTile8Palette(int tile8_id) {
    return session_.UpdateTile8Palette(tile8_id);
  }
  absl::Status SelectTile8(int tile8_id) {
    session_.set_current_tile8(tile8_id);
    return session_.UpdateTile8Palette(tile8_id);
  }
  absl::Status RefreshAllPalettes() { return session_.RefreshAllPalettes(); }
  void DrawPaletteSettings();

  int GetActualPaletteSlot(int palette_button, int sheet_index) const {
    return session_.GetActualPaletteSlot(palette_button, sheet_index);
  }
  int GetSheetIndexForTile8(int tile8_id) const {
    return session_.GetSheetIndexForTile8(tile8_id);
  }
  void SetSlotSheetIds(const std::array<uint16_t, 8>& slot_sheet_ids) {
    session_.SetSlotSheetIds(slot_sheet_ids);
  }
  uint16_t GetSlotSheetId(int slot) const {
    return session_.GetSlotSheetId(slot);
  }
  std::array<uint8_t, 8> ActiveBlocksetSheets() const;
  static absl::Status ResolveTile8DropForOverworldSheet(
      int source_sheet_id, int pixel_x, int pixel_y,
      const std::array<uint8_t, 8>& blockset_sheets, uint16_t* out_tile8_id);
  absl::Status ApplyGfxSubsetDrop(int target_quadrant,
                                  const gui::GfxSubsetDragPayload& subset);
  const std::string& drop_feedback() const { return drop_feedback_; }
  bool drop_feedback_is_error() const { return drop_feedback_is_error_; }
  int GetActualPaletteSlotForCurrentTile16() const {
    return session_.GetActualPaletteSlotForCurrentTile16();
  }
  gfx::SnesPalette CreateRemappedPaletteForViewing(
      const gfx::SnesPalette& source, int target_row) const {
    return session_.CreateRemappedPaletteForViewing(source, target_row);
  }
  int GetEncodedPaletteRow(uint8_t pixel_value) const {
    return session_.GetEncodedPaletteRow(pixel_value);
  }

  absl::Status UpdateROMTile16Data() { return session_.UpdateROMTile16Data(); }
  absl::Status RefreshTile16Blockset() {
    return session_.RefreshTile16Blockset();
  }
  gfx::Tile16* GetCurrentTile16Data() {
    return session_.GetCurrentTile16Data();
  }
  absl::Status RegenerateTile16BitmapFromROM() {
    return session_.RegenerateTile16BitmapFromROM();
  }
  absl::Status UpdateBlocksetBitmap() {
    return session_.UpdateBlocksetBitmap();
  }
  absl::Status PickTile8FromTile16(const ImVec2& position);

  void DrawManualTile8Inputs();

  void SetRom(Rom* rom) { session_.SetRom(rom); }
  Rom* rom() const { return session_.rom(); }
  void SetGameData(zelda3::GameData* game_data) {
    session_.SetGameData(game_data);
  }
  zelda3::GameData* game_data() const { return session_.game_data(); }

  void set_palette(const gfx::SnesPalette& palette) {
    session_.set_palette(palette);
  }
  void SetMapDisplayOverride(
      const std::map<uint16_t, std::array<uint16_t, 4>>& display_words,
      const std::vector<uint8_t>& base_tileset_gfx) {
    session_.SetMapDisplayOverride(display_words, base_tileset_gfx);
  }
  gfx::Bitmap* tile16_blockset_bmp() { return session_.tile16_blockset_bmp(); }
  const gfx::Bitmap& current_tile16_bmp() const {
    return session_.current_tile16_bmp();
  }

  void set_on_document_changed(
      std::function<void(const std::vector<Tile16Commit>&)> callback) {
    session_.set_on_document_changed(std::move(callback));
  }
  void set_on_changes_committed(
      std::function<absl::Status(const std::vector<Tile16Commit>&)> callback) {
    session_.set_on_changes_committed(std::move(callback));
  }
  void set_on_current_tile_changed(std::function<void(int)> callback) {
    session_.set_on_current_tile_changed(std::move(callback));
  }

  int current_palette() const { return session_.current_palette(); }
  // Updates display-only map collision labels; never changes the ROM/table.
  void SetCollisionTypes(const std::array<uint8_t, 0x200>& types);
  void ClearCollisionTypes();
  void set_current_palette(int palette) {
    session_.set_current_palette(palette);
  }
  const gfx::Bitmap& Tile8PreviewBitmapForTesting() const {
    return session_.Tile8PreviewBitmap();
  }
  int current_tile16() const { return session_.current_tile16(); }
  int selected_tile16_for_testing() const {
    return blockset_selector_.GetSelectedTileID();
  }
  int current_tile8() const { return session_.current_tile8(); }
  int active_quadrant() const { return session_.active_quadrant(); }
  void set_active_quadrant(int quadrant) {
    session_.set_active_quadrant(quadrant);
  }
  Tile16EditMode edit_mode() const { return session_.edit_mode(); }
  void set_edit_mode(Tile16EditMode mode) { session_.set_edit_mode(mode); }

  void AnalyzeTile8SourceData() const { session_.AnalyzeTile8SourceData(); }

  absl::Status SaveLayoutToScratch(int slot) {
    return session_.SaveLayoutToScratch(slot);
  }
  absl::Status LoadLayoutFromScratch(int slot);

 private:
  // Canvas uses ImVector<string> (byte copies); labels borrow this stable
  // backing storage rather than temporary strings created during refresh.
  std::array<std::string, 0x200> collision_label_storage_{};
  void DrawTile8UsageOverlay();
  void HandleKeyboardShortcuts();
  // Drawn inside the More popup; paging keys are handled separately so they
  // keep working while the popup is closed.
  absl::Status DrawTile16NavigationHeader(int total_tiles);
  void HandleTile16NavigationShortcuts(int total_tiles);
  // draw_after_tile, when set, is drawn right under the editable tile (the
  // compact layout uses it to place the Tile8 source ahead of the controls).
  absl::Status DrawTile16EditorWorkbenchColumn(
      bool show_debug_info, bool show_advanced_controls,
      const std::function<absl::Status()>& draw_after_tile = {});

  absl::Status DrawCompactActionStatusRow(bool* show_debug_info,
                                          bool* show_advanced_controls);
  absl::Status DrawBrushAndTilePaletteControls(bool show_debug_info);
  absl::Status DrawTile8SourcePanel(float preferred_height = 0.0f);
  absl::Status HandleTile8SourceSelection(bool right_clicked,
                                          float display_scale);
  absl::Status DrawPrimaryActionControls();
  void DrawTile16Metadata();
  // Reconciles the session's Grid / Collision IDs opt-ins with the two
  // canvases that draw them. The session is the source of truth; a change made
  // through a canvas's own context menu is adopted into the session, and a
  // session change (checkbox, menu, init) is pushed to the canvases. Safe to
  // call any number of times per frame.
  void SyncOverlayFlagsWithCanvases();
  absl::Status CloneCurrentToDestination(int dest_id);
  bool HandleGfxSubsetDropTarget(int target_quadrant);

  Tile16EditSession session_;
  gfx::Bitmap stamp_preview_bitmap_;

  std::vector<int> selected_tiles_;
  int selection_start_tile_ = -1;
  bool multi_select_mode_ = false;

  util::NotifyValue<uint32_t> notify_tile16;
  util::NotifyValue<uint8_t> notify_palette;

  gui::Canvas blockset_canvas_{
      "blocksetCanvas", ImVec2(kTilesheetEditorWidth, kTilesheetEditorHeight),
      gui::CanvasGridSize::k32x32};
  gui::TileSelectorWidget blockset_selector_{
      "Tile16BlocksetSelector",
      gui::TileSelectorWidget::Config{.show_hover_tooltip = false}};

  gui::Canvas tile16_edit_canvas_{"Tile16EditCanvas", ImVec2(64, 64),
                                  gui::CanvasGridSize::k8x8, 8.0F};
  gui::Canvas tile8_source_canvas_{
      "Tile8SourceCanvas",
      ImVec2(gfx::kTilesheetWidth * 8, gfx::kTilesheetHeight * 0x10 * 8),
      gui::CanvasGridSize::k32x32};

  gui::Table tile_edit_table_{"##TileEditTable", 3, ImGuiTableFlags_Borders,
                              ImVec2(0, 0)};

  PaletteEditor palette_editor_;
  absl::Status status_;
  std::string last_history_message_;
  std::string drop_feedback_;
  bool drop_feedback_is_error_ = false;
  absl::Status graphics_open_status_;
  absl::Status graphics_refresh_status_;
  int clone_dest_id_ = 0;
  std::function<absl::Status(int, int)> open_graphics_for_quadrant_;
  Services services_;
  // One shared Undo step per open session of the manual properties dialog.
  uint64_t manual_edit_group_ = 0;

  // Per-instance workbench and palette UI state.
  bool show_advanced_controls_ = false;
  bool show_debug_info_ = false;
  bool show_hover_tooltips_ = false;
  bool show_stamp_hover_preview_ = true;
  // Overlay flag values last pushed to the canvases (see
  // SyncOverlayFlagsWithCanvases). Both overlays default off.
  bool overlay_grid_synced_ = false;
  bool overlay_ids_synced_ = false;
  bool fix_sheet_0_ = true;
  bool fix_sprite_sheets_ = true;
  bool use_transparent_for_terrain_ = false;
  int quick_group_ = 0;
  int quick_index_ = 0;
  Tile16UsageFilter local_usage_filter_ = Tile16UsageFilter::kAll;
};

inline absl::Status ResolveTile8DropForOverworldSheet(
    int source_sheet_id, int pixel_x, int pixel_y,
    const std::array<uint8_t, 8>& blockset_sheets, uint16_t* out_tile8_id) {
  return Tile16Editor::ResolveTile8DropForOverworldSheet(
      source_sheet_id, pixel_x, pixel_y, blockset_sheets, out_tile8_id);
}

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_TILE16EDITOR_H
