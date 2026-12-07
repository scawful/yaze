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
#include "absl/status/statusor.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/util/zspr_loader.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"
#include "imgui/imgui.h"

namespace yaze {

class Rom;

namespace editor {

class ToastManager;

/**
 * @brief Dedicated panel for viewing and editing Link, Mask & Wardrobe forms
 *
 * Features:
 * - Visual form gallery: ROM player sheets (14 sheets) + all project custom
 *   masks, wardrobe, and player forms discovered from the custom graphics
 *   manifest with category filtering (All / Masks / Wardrobe / Player)
 * - Sheet thumbnail grid (4-column layout) rendered with real ROM / .pal colors
 * - ZSPR v1 Library Browser with live 4-Mail + Glove preview before applying
 * - Import .zspr to ROM Link or into an active Custom Mask/Wardrobe Form
 * - Export ROM Link or any 14-page Custom Mask/Wardrobe Form as .zspr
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
   * @brief Link sprite palette types (4 ALTTPR mail rows)
   */
  enum class PaletteType {
    kGreenMail = 0,
    kBlueMail = 1,
    kRedMail = 2,
    kBunny = 3
  };

  /**
   * @brief Category filter for the visual form gallery
   */
  enum class FormCategoryFilter {
    kAll = 0,
    kMasks = 1,
    kWardrobe = 2,
    kPlayer = 3
  };

  /**
   * @brief Cached directory entry for the ZSPR Library browser
   */
  struct ZsprLibraryEntry {
    std::string path;
    std::string filename;
    std::string display_name;
    std::string author;
    bool is_link_sprite = false;
    bool valid = false;
    std::string error;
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
  void SetToastManager(ToastManager* toast_manager) {
    toast_manager_ = toast_manager;
  }

  /**
   * @brief Invalidate cached preview thumbnails for a synced custom asset page
   *        and reload active form sheets if it is currently selected.
   */
  void NotifyCustomSheetSynced(const std::string& asset_id, size_t page_index);

  void Draw(bool* p_open) override;
  absl::Status Update();

  bool HasUnsavedChanges() const { return has_unsaved_changes_; }
  void ClearUnsavedChanges() {
    has_unsaved_changes_ = false;
    pre_import_backup_.reset();
    confirm_reset_to_pre_import_ = false;
  }
  void SetHasUnsavedChanges(bool dirty) { has_unsaved_changes_ = dirty; }
  bool has_pre_import_backup() const { return pre_import_backup_.has_value(); }
  bool is_reset_confirmation_pending() const {
    return confirm_reset_to_pre_import_;
  }
  void RequestResetConfirmation();
  void CancelResetConfirmation();
  void ConfirmResetToPreImport();

  // Sheet preview animation playback & shortcut gating (testable headless)
  static bool CanHandlePlaybackShortcuts(bool window_focused,
                                         bool want_text_input,
                                         bool any_popup_open,
                                         bool has_modifier);
  bool is_playing() const { return is_playing_; }
  int selected_sheet() const { return selected_sheet_; }
  float playback_fps() const { return playback_fps_; }
  void set_playback_fps(float fps);
  void TogglePlayback();
  void StepSheet(int delta);
  void AdvancePlayback(float delta_seconds);
  const std::string& action_status() const { return action_status_; }
  bool action_status_is_error() const { return action_status_is_error_; }
  int selected_form_index() const { return selected_form_index_; }
  struct SelectedLinkForm {
    int index = 0;
    std::string id;
    std::string label;
    std::string category;
  };
  SelectedLinkForm selected_form() const;
  // 0 is ROM Link. 1..custom_form_count() are mask, wardrobe, and player forms.
  // An out-of-range index leaves the current form in place.
  absl::Status SelectForm(int index);
  bool sheets_loaded() const { return sheets_loaded_; }
  const absl::Status& last_load_status() const { return load_status_; }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }

  // Form filter & library studio helpers (also testable headless)
  FormCategoryFilter form_category_filter() const {
    return form_category_filter_;
  }
  void set_form_category_filter(FormCategoryFilter filter) {
    form_category_filter_ = filter;
  }
  size_t custom_form_count() const { return mask_asset_indices_.size(); }
  void RefreshCustomForms();
  std::vector<int> VisibleCustomFormIndices() const;
  void ScanZsprLibrary(const std::string& folder_path);
  absl::Status SelectZsprPreviewFile(const std::string& file_path);
  absl::Status ImportZsprIntoCustomForm(const gfx::ZsprData& zspr,
                                        const core::CustomGfxAsset& asset,
                                        int mail_row = 0,
                                        bool update_palette = true);
  absl::StatusOr<gfx::ZsprData> BuildZsprFromActiveForm(
      const gfx::ZsprMetadata& meta) const;
  absl::Status ExportActiveFormToZsprFile(const std::string& path,
                                          const gfx::ZsprMetadata& meta) const;
  const std::vector<ZsprLibraryEntry>& zspr_entries() const {
    return zspr_entries_;
  }
  const std::optional<gfx::ZsprData>& preview_zspr() const {
    return preview_zspr_;
  }

 private:
  void DrawToolbar();
  void DrawVisualFormStrip();
  void RetireLoadedSheets();
  void RetirePreviewZsprSheets();
  CustomGfxPreviewCache& PreviewCache();

  void DrawSheetGrid();
  void DrawSheetThumbnail(int sheet_index);
  void DrawPreviewCanvas();
  void DrawPaletteSelector();
  void DrawInfoPanel();
  void DrawZsprLibraryTab();
  void DrawZsprMailAndGloveSwatches(const gfx::ZsprData& zspr);
  void DrawZsprPreviewSheetGrid();
  void RebuildPreviewZsprSheets();
  void UpdatePreviewZsprPalette();
  void SeedExportMetadataFromActiveForm();

  void ImportZspr();
  void ApplyLoadedZspr();
  void ApplyZsprToRomWithBackup(const gfx::ZsprData& zspr);
  void ResetToVanilla();
  void OpenSheetInPixelEditor();
  void SetActionStatus(const std::string& message, bool is_error,
                       bool emit_toast = true);
  void HandlePlaybackShortcuts();

  absl::Status LoadLinkSheets();
  absl::Status LoadCustomFormSheets(size_t form_list_index);
  const core::CustomGfxAsset* ActiveCustomForm() const;
  void ApplySelectedPalette();

  static const char* GetPaletteName(PaletteType type);
  static bool IsFormAsset(const core::CustomGfxAsset& asset);
  static bool MatchesCategoryFilter(const core::CustomGfxAsset& asset,
                                    FormCategoryFilter filter);

  GraphicsEditorState* state_;
  Rom* rom_;
  ToastManager* toast_manager_ = nullptr;
  ProjectGetter project_getter_;
  CustomSheetPageOpener custom_sheet_opener_;

  std::vector<gfx::Bitmap> link_sheets_;
  bool sheets_loaded_ = false;
  absl::Status load_status_ = absl::OkStatus();

  // Custom player/mask/wardrobe forms discovered from yaze_editable_manifest.json.
  bool custom_manifest_loaded_ = false;
  std::string custom_manifest_key_;
  std::optional<core::CustomGfxManifest> custom_manifest_;
  std::vector<size_t> mask_asset_indices_;
  // 0 = ROM Link (Base ROM); 1..N = custom mask/wardrobe/player index + 1.
  int selected_form_index_ = 0;
  FormCategoryFilter form_category_filter_ = FormCategoryFilter::kAll;

  // UI state
  int selected_sheet_ = 0;
  PaletteType selected_palette_ = PaletteType::kGreenMail;
  bool ShouldShowHoverDetails() const;
  bool is_playing_ = false;
  float playback_fps_ = 4.0f;
  float playback_accum_seconds_ = 0.0f;
  bool confirm_reset_to_pre_import_ = false;

  bool has_unsaved_changes_ = false;
  struct PreImportBackup {
    uint32_t gfx_offset = 0;
    std::vector<uint8_t> gfx_bytes;
    uint32_t palette_offset = 0;
    std::vector<uint8_t> palette_bytes;
    uint32_t glove_offset = 0;
    std::vector<uint8_t> glove_bytes;
  };
  std::optional<PreImportBackup> pre_import_backup_;
  uint64_t rom_reload_generation_ = 0;
  std::string action_status_;
  bool action_status_is_error_ = false;
  bool show_hover_details_ = false;

  // Preview canvas
  gui::Canvas preview_canvas_;
  float preview_zoom_ = 4.0f;

  // Currently applied ROM ZSPR (if any)
  std::optional<gfx::ZsprData> loaded_zspr_;

  // ZSPR Library Browser & Live 4-Mail Preview state
  std::array<char, 512> zspr_library_dir_buf_{};
  ImGuiTextFilter zspr_search_filter_;
  std::vector<ZsprLibraryEntry> zspr_entries_;
  int selected_zspr_entry_ = -1;
  std::optional<gfx::ZsprData> preview_zspr_;
  std::string preview_zspr_path_;
  int preview_zspr_mail_index_ = 0;
  bool zspr_import_update_palette_ = true;
  int zspr_import_target_form_idx_ = 0;  // Index into mask_asset_indices_
  std::vector<gfx::Bitmap> preview_zspr_sheets_;
  std::vector<std::vector<uint8_t>> preview_zspr_sheet_pixels_;

  // Export as .zspr inputs
  std::array<char, 128> export_display_name_{};
  std::array<char, 128> export_author_{};
  std::array<char, 64> export_rom_name_{};
  int last_seeded_export_form_ = -1;

  CustomGfxPreviewCache* external_preview_cache_ = nullptr;
  std::unique_ptr<CustomGfxPreviewCache> owned_preview_cache_;

  static constexpr float kThumbnailSize = 64.0f;
  static constexpr float kThumbnailPadding = 4.0f;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_LINK_SPRITE_PANEL_H
