#ifndef YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_PANEL_H
#define YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_PANEL_H

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_save_plan.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "app/editor/graphics/sheet_browser_source_presentation.h"
#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "core/palette_catalog.h"
#include "core/sheet_associations.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct GameData;
}  // namespace zelda3
namespace project {
struct YazeProject;
}  // namespace project

namespace editor {

class UndoManager;

/**
 * @brief WindowContent for browsing and selecting graphics sheets
 *
 * Displays loaded ROM and explicitly source-backed graphics sheets through FE.
 * Supports single/multi-select, search/filter, and batch operations.
 */
class SheetBrowserPanel : public WindowContent {
 public:
  explicit SheetBrowserPanel(GraphicsEditorState* state) : state_(state) {}
  ~SheetBrowserPanel() override;

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "graphics.sheet_browser_v2"; }
  std::string GetDisplayName() const override { return "Sheet Browser"; }
  std::string GetIcon() const override { return ICON_MD_VIEW_LIST; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  int GetPriority() const override { return 10; }

  // ==========================================================================
  // WindowContent Lifecycle
  // ==========================================================================

  /**
   * @brief Initialize the panel
   */
  void Initialize();

  /**
   * @brief Draw the sheet browser UI
   */
  void Draw(bool* p_open) override;

  /**
   * @brief Legacy Update method for backward compatibility
   * @return Status of the render operation
   */
  absl::Status Update();

  /**
   * @brief Where free-block and "used by" data come from. The project
   * getter may return null (no project open).
   */
  void SetDataSources(
      Rom* rom, zelda3::GameData* game_data,
      std::function<const project::YazeProject*()> project_getter);

  /**
   * @brief Rebuild the sheet inventory from the ROM buffer. Runs lazily on
   * the first draw and when the ROM changes.
   */
  void RefreshInventory();

  const std::optional<zelda3::GfxSheetInventory>& inventory() const {
    return inventory_;
  }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }

  enum class ThumbnailDragMode {
    kSheet = 0,
    kTile8 = 1,
    kBlock16 = 2,
  };
  ThumbnailDragMode thumbnail_drag_mode() const { return thumbnail_drag_mode_; }
  void set_thumbnail_drag_mode(ThumbnailDragMode mode) {
    thumbnail_drag_mode_ = mode;
  }

  using LabelSetter =
      std::function<absl::Status(uint16_t sheet, const std::string& label)>;
  using LabelImporter =
      std::function<absl::StatusOr<int>(const std::string& csv_text)>;

  /**
   * @brief Project-label writers. Unset callbacks disable label editing.
   */
  void SetLabelCallbacks(LabelSetter setter, LabelImporter importer) {
    label_setter_ = std::move(setter);
    label_importer_ = std::move(importer);
  }

  void SetOpenInImageImportCallbacks(
      std::function<void(const std::string& file_path,
                         const std::string& label)>
          open_file,
      std::function<void(util::PngImage png, const std::string& label, int bpp)>
          open_png) {
    catalog_browser_.open_file_in_image_import = std::move(open_file);
    catalog_browser_.open_png_in_image_import = std::move(open_png);
  }

  /**
   * @brief Where PNG imports push their undo steps. Unset means no undo.
   */
  void SetUndoManager(UndoManager* undo_manager) {
    undo_manager_ = undo_manager;
  }

  using SavePlanner =
      std::function<absl::StatusOr<std::vector<GraphicsSavePlanEntry>>()>;
  /**
   * @brief Source of the "Pending graphics save" preflight list
   * (GraphicsEditor::PlanGraphicsSave). Unset hides the list.
   */
  void SetSavePlanner(SavePlanner planner) {
    save_planner_ = std::move(planner);
  }
  /**
   * @brief True for sheets that save into the ROM in place under a bound
   * graphics source (GraphicsEditor::IsSharedRomSheet). Unset shows no
   * shared-sheet warning.
   */
  void SetSharedSheetQuery(std::function<bool(uint16_t)> query) {
    shared_sheet_query_ = std::move(query);
  }

  using CustomSheetPageOpener = std::function<absl::Status(
      const core::CustomGfxManifest&, const core::CustomGfxAsset&, size_t)>;
  using ActiveCustomSheetQuery =
      std::function<std::optional<std::pair<std::string, size_t>>()>;
  /**
   * @brief Opens a custom manifest page in the scratch pixel editor with its
   * associated BGR555 palette and sync binding.
   */
  void SetCustomSheetPageOpener(CustomSheetPageOpener opener) {
    custom_sheet_opener_ = std::move(opener);
  }
  void SetCustomPreviewCache(CustomGfxPreviewCache* cache) {
    external_preview_cache_ = cache;
  }
  void SetActiveCustomSheetQuery(ActiveCustomSheetQuery query) {
    active_custom_sheet_query_ = std::move(query);
  }
  /**
   * @brief Quick actions from the Sheet Browser / Metadata Inspector.
   */
  void SetEditInPixelEditorCallback(std::function<void(uint16_t)> callback) {
    edit_in_pixel_editor_callback_ = std::move(callback);
  }
  void RequestSearchFocus() { focus_search_ = true; }
  void SetSendToScratchCallback(
      std::function<absl::Status(uint16_t)> callback) {
    send_to_scratch_callback_ = std::move(callback);
  }
  const std::optional<core::CustomGfxManifest>& custom_manifest() const {
    return custom_manifest_;
  }
  const core::SheetAssociations* sheet_associations() const;
  const core::PaletteCatalog* palette_catalog() const;
  // Opens a specific page of a manifest asset by ID, reloading the manifest
  // lazily if needed. Used by the Pixel Editor multi-page stepper.
  absl::Status OpenCustomAssetPage(const std::string& asset_id,
                                   size_t page_index);
  // Switches to the Custom Sheets tab and focuses `asset_id` in its page
  // gallery (clearing conflicting category/search filters if necessary).
  absl::Status FocusCustomAsset(const std::string& asset_id);
  const std::string& selected_custom_asset_id() const {
    return selected_custom_asset_id_;
  }
  // Draws a visual thumbnail grid picker for all pages of `asset_id` (intended
  // for popups inside the Pixel Editor context bar). Returns true if a page
  // was clicked.
  bool DrawCustomPageQuickPicker(const std::string& asset_id,
                                 size_t current_page_index);
  void NotifyCustomSheetSynced(const std::string& asset_id, size_t page_index);

 private:
  enum class SheetRangeFilter {
    kAll = 0,
    kSourceBacked = 1,
    kExpandedSource = 2,
  };

  bool IsSourceBackedSheet(int sheet_id) const;
  std::optional<uint8_t> ActiveOosgWorldId() const;
  SheetSourceOrigin ResolveSourceOrigin(uint16_t sheet_id) const;
  std::string CachedSourceSha1Short(uint16_t sheet_id,
                                    const SheetSourceOrigin& origin) const;
  SheetRomSyncState ResolveRomSyncState(
      uint16_t sheet_id, const SheetSourceOrigin& origin,
      std::string* source_sha1_out = nullptr) const;
  SheetCardPresentation BuildCardPresentation(
      uint16_t sheet_id, const SheetClassification& info,
      const gfx::Bitmap* bitmap = nullptr) const;
  CustomGfxPreviewCache& PreviewCache();
  void EnsureCustomManifestLoaded();
  void EnsureAssociationsAndCatalogLoaded() const;
  void DrawSourceContextBanner();
  void DrawActiveCustomDetails();
  void RefreshCustomManifest();
  void DrawCustomSheetsTab();
  void DrawCustomAssetGallery(
      const core::CustomGfxManifest& manifest,
      const std::vector<size_t>& filtered_indices,
      const std::optional<std::pair<std::string, size_t>>& active_custom);
  void DrawCustomAssetPageGallery(
      const core::CustomGfxManifest& manifest,
      const core::CustomGfxAsset& asset,
      const std::vector<size_t>& filtered_indices, size_t filtered_pos,
      const std::optional<std::pair<std::string, size_t>>& active_custom);
  void OpenCustomSheetPageAndReport(const core::CustomGfxManifest& manifest,
                                    const core::CustomGfxAsset& asset,
                                    size_t page_index);
  /**
   * @brief Draw the search/filter bar
   */
  void DrawSearchBar();
  void DrawSheetPreviewControls();
  void DrawCuratedPaletteSwitcher(const SheetClassification& classification);

  /**
   * @brief Draw the sheet grid view
   */
  void DrawSheetGrid();

  /**
   * @brief Draw a single sheet thumbnail
   * @param sheet_id Loaded sheet index (00-FE; FF is reserved)
   * @param bitmap The bitmap to display
   * @param fit_scale Display scale factor computed for the grid row
   */
  void DrawSheetThumbnail(int sheet_id, gfx::Bitmap& bitmap, float fit_scale);
  bool BuildSheetSubsetPayload(int sheet_id, const gfx::Bitmap& bitmap,
                               int subset_size, int origin_x, int origin_y,
                               gui::GfxSubsetDragPayload* out) const;
  void DrawSubsetDragTooltip(const gui::GfxSubsetDragPayload& subset,
                             const gfx::Bitmap& bitmap) const;

  /**
   * @brief Draw batch operation buttons
   */
  void DrawBatchOperations();

  /**
   * @brief Progressive-disclosure Metadata & Usages Inspector for the
   * selected sheet.
   */
  void DrawSelectedSheetInfo();
  void DrawInspectorSummaryCard(uint16_t sheet_id,
                                const SheetClassification& info);
  void DrawInspectorWhereUsed(uint16_t sheet_id,
                              const SheetClassification& info);
  void DrawInspectorAdvancedDetails(uint16_t sheet_id,
                                    const SheetClassification& info);
  void EnsureSpecNotesLoaded() const;
  std::string SheetSpecNote(uint16_t sheet_id) const;
  std::string SheetSourcePath(uint16_t sheet_id) const;
  std::string ResolveMapDisplayName(int area_id) const;
  std::string ResolveRoomDisplayName(int room_id) const;
  void TriggerEditInPixelEditor(uint16_t sheet_id);
  void TriggerSendToScratch(uint16_t sheet_id);

  GraphicsEditorState* state_;
  gui::Canvas thumbnail_canvas_;

  // Search/filter state
  enum class BrowserMode {
    kAll = 0,
    kUsed,
    kUnused,
    kModified,
    kSourceTargets,
  };
  char search_buffer_[48] = {0};
  bool focus_search_ = false;
  int filter_min_ = 0;
  int filter_max_ = gfx::kGraphicsSheetCapacity - 1;
  bool show_only_modified_ = false;  // Kept for popup parity; BrowserMode wins.
  BrowserMode browser_mode_ = BrowserMode::kAll;
  SheetRangeFilter range_filter_ = SheetRangeFilter::kAll;
  std::optional<SheetSemanticCategory> role_filter_;
  bool PassesBrowserFilter(int sheet_id) const;
  void DrawHoverInspector(int sheet_id, const gfx::Bitmap& bitmap);

  // Grid layout
  float thumbnail_scale_ = 2.0f;
  int columns_ = 2;
  ThumbnailDragMode thumbnail_drag_mode_ = ThumbnailDragMode::kSheet;
  int active_drag_sheet_id_ = -1;
  gui::GfxSubsetDragPayload active_drag_subset_{};

  // Inventory (free blocks, reserved, used by), built from the ROM buffer.
  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  std::function<const project::YazeProject*()> project_getter_;
  std::optional<zelda3::GfxSheetInventory> inventory_;
  std::string inventory_error_;
  const Rom* inventory_rom_ = nullptr;
  std::optional<zelda3::GfxSheetWindowWorld> inventory_window_world_;
  bool show_free_blocks_ = true;
  bool default_palettes_seeded_ = false;
  bool pending_select_details_tab_ = false;
  bool expand_all_ow_used_ = false;
  bool expand_all_room_used_ = false;
  uint16_t expand_used_for_sheet_ = 0xFFFF;
  std::string action_status_;
  bool action_status_is_error_ = false;

  // Project sheet labels.
  std::string SheetLabel(uint16_t sheet) const;
  void DrawSheetLabelEditor(uint16_t sheet_id);
  LabelSetter label_setter_;
  LabelImporter label_importer_;
  int label_edit_sheet_ = -1;
  std::string label_buffer_;
  std::string label_status_;

  // PNG export and import (sheet_png_transfer). Imports are previewed, then
  // applied to the Arena as one undo step per sheet; saving the ROM writes
  // them through GraphicsEditor::Save.
  void DrawPngTransfer(uint16_t sheet_id);
  void ExportSheetPngWithDialog(uint16_t sheet_id);
  absl::StatusOr<zelda3::SheetPalette> PngPalette(int sheet_id = -1);
  void SetPngStatus(std::string message, bool is_error);
  CatalogTileBrowserState catalog_browser_;
  UndoManager* undo_manager_ = nullptr;
  int png_palette_mode_ =
      0;  // 0 gray, 1 explicit left, 2 sprite, 3 loaded slot
  int png_room_ = 0;
  int png_room_slot_ = -1;
  int png_palette_row_ = 2;
  int png_first_block_ = 0;  // 16x16 block a sheet import starts at
  std::string png_path_;     // typed PNG path; empty picks in a dialog
  std::vector<SheetPngImportPreview> png_pending_;
  std::string png_status_;
  bool png_status_is_error_ = false;

  // Pending graphics save: the preflight for the dirty sheets, computed on
  // request because it runs the writer on a copy of the ROM.
  void DrawPendingSave();
  std::string SheetUsageSummary(uint16_t sheet_id) const;
  SavePlanner save_planner_;
  // Warns that the current sheet is shared with other areas.
  void DrawSharedSheetWarning();
  std::function<bool(uint16_t)> shared_sheet_query_;
  std::vector<GraphicsSavePlanEntry> save_plan_;
  std::string save_plan_error_;
  std::set<uint16_t> save_plan_sheets_;  // the dirty set the plan describes

  // Custom planar graphics manifest browser (Custom Sheets tab).
  std::optional<core::CustomGfxManifest> custom_manifest_;
  std::string custom_manifest_error_;
  std::string custom_manifest_key_;
  bool custom_manifest_loaded_ = false;
  enum class Collection { Sheets, Custom, Sprites, Forms, Outfits };
  Collection collection_ = Collection::Sheets;
  struct OutfitLibrary;
  std::shared_ptr<OutfitLibrary> outfits_;
  void DrawOutfits();
  std::vector<int> VisibleSheets() const;
  std::vector<int> visible_sheets_;
  std::vector<size_t> custom_matches_, sprite_matches_, form_matches_;
  std::vector<size_t> outfit_matches_;
  void DrawCollections(bool changed);
  std::string selected_custom_category_;
  std::string selected_custom_asset_id_;
  std::string custom_status_;
  bool custom_status_is_error_ = false;
  bool pending_select_custom_sheets_tab_ = false;
  bool ShouldShowHoverDetails() const;

  CustomSheetPageOpener custom_sheet_opener_;
  ActiveCustomSheetQuery active_custom_sheet_query_;
  std::function<void(uint16_t)> edit_in_pixel_editor_callback_;
  std::function<absl::Status(uint16_t)> send_to_scratch_callback_;
  CustomGfxPreviewCache* external_preview_cache_ = nullptr;
  std::unique_ptr<CustomGfxPreviewCache> owned_preview_cache_;
  bool show_hover_details_ = false;

  mutable std::optional<core::SheetAssociations> sheet_associations_;
  mutable std::optional<core::PaletteCatalog> palette_catalog_;
  mutable std::string associations_project_key_;
  mutable SheetSourceSpecMetadataIndex spec_metadata_;
  mutable std::string spec_notes_key_;
  mutable std::string source_sha1_cache_key_;
  mutable std::map<std::pair<int, uint16_t>, std::string> source_sha1_cache_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_PANEL_H
