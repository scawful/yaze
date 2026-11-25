#ifndef YAZE_APP_EDITOR_GRAPHICS_LINK_SPRITE_PANEL_H
#define YAZE_APP_EDITOR_GRAPHICS_LINK_SPRITE_PANEL_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/util/zspr_loader.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"

namespace yaze {

class Rom;

namespace editor {

/**
 * @brief Dedicated panel for viewing and editing Link & Custom Mask Form sheets
 *
 * Features:
 * - Visual form gallery: ROM player sheets (14 sheets) + all project custom
 *   mask/player forms discovered from the custom graphics manifest
 * - Sheet thumbnail grid (4-column layout) rendered with real ROM / .pal colors
 * - ZSPR import support for ROM Link
 * - 1-click & double-click open in Pixel Editor with Save & Sync to Repo
 */
class LinkSpritePanel : public WindowContent {
  friend class GraphicsEditorUnitTestPeer;

 public:
  static constexpr int kNumLinkSheets = 14;
  using ProjectGetter = std::function<const project::YazeProject*()>;
  using CustomSheetPageOpener = std::function<absl::Status(
      const core::CustomGfxManifest&, const core::CustomGfxAsset&, size_t)>;

  /**
   * @brief Link sprite palette types
   */
  enum class PaletteType {
    kGreenMail = 0,
    kBlueMail = 1,
    kRedMail = 2,
    kBunny = 3
  };

  LinkSpritePanel(GraphicsEditorState* state, Rom* rom);
  ~LinkSpritePanel() override;

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "graphics.link_sprite"; }
  std::string GetDisplayName() const override { return "Link & Mask Sprites"; }
  std::string GetIcon() const override { return ICON_MD_PERSON; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  int GetPriority() const override { return 40; }

  // ==========================================================================
  // WindowContent Lifecycle
  // ==========================================================================

  /**
   * @brief Initialize the panel and load Link sheets
   */
  void Initialize();

  void SetRom(Rom* rom, uint64_t reload_generation = 0,
              bool force_reload = false);
  uint64_t rom_reload_generation() const { return rom_reload_generation_; }
  void SetProjectGetter(ProjectGetter getter) {
    project_getter_ = std::move(getter);
    custom_manifest_loaded_ = false;
  }
  void SetCustomSheetPageOpener(CustomSheetPageOpener opener) {
    custom_sheet_opener_ = std::move(opener);
  }
  void SetCustomPreviewCache(CustomGfxPreviewCache* cache) {
    external_preview_cache_ = cache;
  }

  /**
   * @brief Invalidate cached preview thumbnails for a synced custom asset page
   *        and reload active form sheets if it is currently selected.
   */
  void NotifyCustomSheetSynced(const std::string& asset_id, size_t page_index);

  /**
   * @brief Draw the panel UI (WindowContent interface)
   */
  void Draw(bool* p_open) override;

  /**
   * @brief Legacy Update method for backward compatibility
   * @return Status of the render operation
   */
  absl::Status Update();

  /**
   * @brief Check if the panel has unsaved changes
   */
  bool HasUnsavedChanges() const { return has_unsaved_changes_; }
  void ClearUnsavedChanges() {
    has_unsaved_changes_ = false;
    pre_import_backup_.reset();
  }
  void SetHasUnsavedChanges(bool dirty) { has_unsaved_changes_ = dirty; }
  bool has_pre_import_backup() const { return pre_import_backup_.has_value(); }
  int selected_form_index() const { return selected_form_index_; }
  bool sheets_loaded() const { return sheets_loaded_; }
  const absl::Status& last_load_status() const { return load_status_; }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }

 private:
  /**
   * @brief Draw the toolbar with Import/Reset buttons
   */
  void DrawToolbar();
  void DrawVisualFormStrip();
  void RetireLoadedSheets();
  CustomGfxPreviewCache& PreviewCache();

  /**
   * @brief Draw the 4x4 sheet selection grid
   */
  void DrawSheetGrid();

  /**
   * @brief Draw a single Link sheet thumbnail
   */
  void DrawSheetThumbnail(int sheet_index);

  /**
   * @brief Draw the preview canvas for selected sheet
   */
  void DrawPreviewCanvas();

  /**
   * @brief Draw the palette selector dropdown
   */
  void DrawPaletteSelector();

  /**
   * @brief Draw info panel with stats
   */
  void DrawInfoPanel();

  /**
   * @brief Handle ZSPR file import
   */
  void ImportZspr();
  void ApplyLoadedZspr();

  /**
   * @brief Reset Link sheets to vanilla ROM data
   */
  void ResetToVanilla();

  /**
   * @brief Open selected sheet in the main pixel editor
   */
  void OpenSheetInPixelEditor();

  /**
   * @brief Load Link graphics sheets from ROM or the active custom mask form
   */
  absl::Status LoadLinkSheets();
  absl::Status LoadCustomFormSheets(size_t form_list_index);
  void RefreshCustomForms();
  const core::CustomGfxAsset* ActiveCustomForm() const;

  /**
   * @brief Apply the selected palette to Link sheets for display
   */
  void ApplySelectedPalette();

  /**
   * @brief Get the name of a palette type
   */
  static const char* GetPaletteName(PaletteType type);

  GraphicsEditorState* state_;
  Rom* rom_;
  ProjectGetter project_getter_;
  CustomSheetPageOpener custom_sheet_opener_;

  // Loaded sheets for the currently active form (14 for ROM Link, N for masks).
  std::vector<gfx::Bitmap> link_sheets_;
  bool sheets_loaded_ = false;
  absl::Status load_status_ = absl::OkStatus();

  // Custom player/mask forms discovered from yaze_editable_manifest.json.
  bool custom_manifest_loaded_ = false;
  std::string custom_manifest_key_;
  std::optional<core::CustomGfxManifest> custom_manifest_;
  std::vector<size_t> mask_asset_indices_;
  // 0 = ROM Link (Base ROM); 1..N = custom mask/player form index + 1.
  int selected_form_index_ = 0;

  // UI state
  int selected_sheet_ = 0;
  PaletteType selected_palette_ = PaletteType::kGreenMail;
  bool ShouldShowHoverDetails() const;

  bool has_unsaved_changes_ = false;
  struct PreImportBackup {
    uint32_t gfx_offset = 0;
    std::vector<uint8_t> gfx_bytes;
    uint32_t palette_offset = 0;
    std::vector<uint8_t> palette_bytes;
  };
  std::optional<PreImportBackup> pre_import_backup_;
  uint64_t rom_reload_generation_ = 0;
  std::string action_status_;
  bool action_status_is_error_ = false;
  bool show_hover_details_ = false;

  // Preview canvas
  gui::Canvas preview_canvas_;
  float preview_zoom_ = 4.0f;

  // Currently loaded ZSPR (if any)
  std::optional<gfx::ZsprData> loaded_zspr_;
  CustomGfxPreviewCache* external_preview_cache_ = nullptr;
  std::unique_ptr<CustomGfxPreviewCache> owned_preview_cache_;

  // Thumbnail size
  static constexpr float kThumbnailSize = 64.0f;
  static constexpr float kThumbnailPadding = 4.0f;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_LINK_SPRITE_PANEL_H
