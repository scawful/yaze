#ifndef YAZE_APP_EDITOR_SPRITE_EDITOR_H
#define YAZE_APP_EDITOR_SPRITE_EDITOR_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"

#include "app/editor/editor.h"
#include "app/editor/sprite/panels/sprite_editor_panels.h"
#include "app/editor/sprite/sprite_directory_view.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "app/editor/sprite/sprite_undo_actions.h"
#include "app/editor/sprite/zsprite.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "core/custom_gfx_manifest.h"
#include "rom/rom.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/sprite/sprite_catalog.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze {
namespace editor {

constexpr ImGuiTabItemFlags kSpriteTabFlags =
    ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip;

constexpr ImGuiTabBarFlags kSpriteTabBarFlags =
    ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_Reorderable |
    ImGuiTabBarFlags_FittingPolicyShrink | ImGuiTabBarFlags_TabListPopupButton;

constexpr ImGuiTableFlags kSpriteTableFlags =
    ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
    ImGuiTableFlags_Hideable | ImGuiTableFlags_BordersOuter |
    ImGuiTableFlags_BordersV;

/**
 * @class SpriteEditor
 * @brief Allows the user to edit sprites.
 *
 * This class provides functionality for updating the sprite editor, drawing the
 * editor table, drawing the sprite canvas, and drawing the current sheets.
 * Supports both vanilla ROM sprites and custom ZSM format sprites.
 */
class ActorReview;
class SpriteEditor : public Editor {
  friend class AuthoringSaveWorkflowTestPeer;
  friend struct SpriteEditorPreviewTestPeer;
  friend class SpriteEditorUnitTestPeer;

 public:
  enum class SpriteMode { kVanilla, kCustom };
  explicit SpriteEditor(Rom* rom = nullptr);
  ~SpriteEditor() override;

  void Initialize() override;
  absl::Status Load() override;
  absl::Status Update() override;
  absl::Status Undo() override { return undo_manager_.Undo(); }
  absl::Status Redo() override { return undo_manager_.Redo(); }
  absl::Status Cut() override;
  absl::Status Copy() override;
  absl::Status Paste() override;
  absl::Status Find() override;
  bool CanFind() const override { return true; }
  absl::Status Save() override;
  // Background saves retain untitled documents instead of opening Save As.
  absl::Status SaveForAutosave();
  absl::Status ValidateSaveDestinations() const;
  bool HasPendingSpriteChanges() const {
    return !dirty_sprite_indices_.empty() || sprite_bindings_pending_;
  }
  absl::Status PrepareProjectSave() { return Save(); }
  void ProjectSaveCommitted() { sprite_bindings_pending_ = false; }

  void SetDependencies(const EditorDependencies& deps) override;
  void SetGameData(zelda3::GameData* game_data) override;
  EditorContextSnapshot BuildContextSnapshot() const override;
  void InvalidateRomBackedState();
  absl::Status RefreshRomBackedState();
  uint64_t rom_reload_generation() const { return rom_reload_generation_; }
  SpriteMode active_mode() const { return active_mode_; }
  int selected_sheet_tile_id(bool custom = true) const {
    return custom ? selected_sheet_tile_id_ : vanilla_selected_sheet_tile_id_;
  }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }
  project::YazeProject* project() const {
    if (dependencies_.project_context_provider) {
      if (auto* active = dependencies_.project_context_provider())
        return active;
    }
    return Editor::project();
  }
  // Catalog failures are panel-local and never block unrelated editor loading.
  absl::Status ReloadSpriteCatalog();
  absl::Status OpenCatalogSource(const zelda3::SpriteSourceBinding& binding);
  const std::optional<zelda3::SpriteCatalog>& sprite_catalog() const {
    return sprite_catalog_;
  }
  const std::optional<zelda3::SpriteSourceDocument>& catalog_source() const {
    return catalog_source_;
  }

  absl::Status ImportCatalogDraw(const zelda3::SpriteSourceBinding& binding,
                                 const std::string& catalog_key = "");
  absl::Status OpenSpriteAsset(const std::string& path);
  absl::Status OpenOrReloadSpriteAsset(const std::string& path,
                                       bool force_reload);

  using JumpToCustomSheetCallback = std::function<void(
      const std::string& asset_id, std::optional<size_t> page_index,
      bool open_pixel_editor)>;

  /** Reload the project's custom graphics manifest when project/paths/session change. */
  void RefreshCustomGfxManifestIfChanged();

  const std::optional<core::CustomGfxManifest>& custom_gfx_manifest() const {
    return custom_gfx_manifest_;
  }
  const absl::Status& custom_gfx_manifest_status() const {
    return custom_gfx_manifest_status_;
  }

  /** Find manifest assets matching a catalog family/variant (explicit custom_gfx or name/key). */
  std::vector<const core::CustomGfxAsset*> FindMatchingCustomGfxAssets(
      const zelda3::SpriteCatalogFamily& family,
      const zelda3::SpriteCatalogVariant* variant = nullptr);

  /** Find manifest assets matching a key, label, or explicit manifest asset ID. */
  std::vector<const core::CustomGfxAsset*>
  FindMatchingCustomGfxAssetsForKeyOrName(
      const std::string& query_key, const std::string& query_name = "",
      const std::string& explicit_asset_id = "");

  /** Navigate to a custom manifest asset in Graphics Editor's Sheet Browser (or Pixel Editor). */
  absl::Status JumpToCustomSheet(
      const std::string& asset_id,
      std::optional<size_t> page_index = std::nullopt,
      bool open_pixel_editor = false);

  /** Optional test/override hook invoked instead of publishing to the event bus. */
  void SetJumpToCustomSheetCallback(JumpToCustomSheetCallback callback) {
    jump_to_custom_sheet_callback_ = std::move(callback);
  }
  absl::Status SaveSpriteAsset(const std::string& path);
  absl::Status ReloadProjectSpriteAssets();
  absl::Status ReloadCleanOpenSpriteAssets();
  absl::Status CheckCurrentSpriteSource();
  absl::StatusOr<std::string> ExportCurrentSpriteDraw();
  absl::StatusOr<std::string> ExportCurrentSpriteZsmAsm();
  absl::Status SetSpriteBehavior(const project::SpriteBehavior& behavior);
  absl::Status BindOracleBehaviorProfile();
  absl::StatusOr<std::string> ExportCurrentSpriteBehavior(
      const std::string& prefix);
  absl::Status SetSpriteGraphics(
      const std::array<uint8_t, 8>& sheets,
      const std::array<project::SpritePaletteBinding, 8>& rows);
  absl::Status SetSpriteGraphicsSource(
      int slot, const project::SpriteGraphicsSource& source);
  // Known static poses become detached copies. IDs without a static layout
  // become explicitly empty templates; this never patches vanilla draw code.
  absl::Status CreateSpriteAssetFromVanilla(int sprite_id);
  const project::SpriteAssetBinding* current_sprite_binding() const;

  const zsprite::ZSprite* current_custom_sprite() const {
    return current_custom_sprite_index_ >= 0 &&
                   current_custom_sprite_index_ <
                       static_cast<int>(custom_sprites_.size())
               ? &custom_sprites_[current_custom_sprite_index_]
               : nullptr;
  }

  /** Navigate to a sprite ID in the Sprite Directory panel. */
  void SelectDirectorySprite(int sprite_id);
  int selected_directory_sprite() const { return sprite_directory_.selected(); }
  std::string selected_directory_sprite_name() const {
    return sprite_directory_.SelectedDisplayName();
  }
  const char* selected_directory_sprite_name_source() const {
    return sprite_directory_.SelectedNameSource();
  }

  ActorReview& actor_review();
  void set_rom(Rom* rom);
  Rom* rom() const { return rom_; }

 private:
  std::optional<zsprite::Frame> frame_clipboard_;
  absl::Status draw_export_status_;
  void DrawSpriteAssetBindings();
  void DrawSpriteBehaviorPanel();
  int selected_behavior_action_ = 0;
  char behavior_prefix_[65] = "Sprite_CustomBehavior";
  std::string behavior_candidate_;
  absl::Status behavior_status_;
  void ApplyCurrentSpriteBinding();
  std::vector<project::SpriteAssetBinding> custom_sprite_bindings_;
  absl::Status asset_load_status_;
  absl::Status asset_binding_status_;
  absl::Status palette_binding_status_;
  absl::Status graphics_binding_status_;
  absl::Status vanilla_palette_binding_status_;
  absl::Status vanilla_graphics_binding_status_;
  absl::Status graphics_source_edit_status_;
  absl::Status source_check_status_;
  bool source_checked_ = false;
  int graphics_source_slot_ = 0;
  int graphics_source_kind_ = 0;
  int graphics_source_bpp_ = 3;
  uint32_t graphics_source_offset_ = 0;
  char graphics_source_path_[4097] = {};
  int graphics_source_document_ = -1;
  int graphics_source_loaded_slot_ = -1;
  void DrawGraphicsSourceBindings();
  absl::Status OpenBoundBinInScratch(int slot);
  void DrawSpriteCatalog();
  void RefreshCatalogIfChanged();
  void DrawCustomGfxAssetJumpList(
      const std::vector<const core::CustomGfxAsset*>& matches,
      absl::Status* out_status = nullptr);
  std::optional<zelda3::SpriteCatalog> sprite_catalog_;
  SpriteDirectoryView sprite_directory_;
  std::optional<zelda3::SpriteSourceDocument> catalog_source_;
  absl::Status catalog_status_;
  absl::Status catalog_source_status_;
  const project::YazeProject* catalog_project_ = nullptr;
  size_t catalog_session_id_ = 0;
  std::optional<core::CustomGfxManifest> custom_gfx_manifest_;
  absl::Status custom_gfx_manifest_status_;
  const project::YazeProject* custom_gfx_manifest_project_ = nullptr;
  std::string custom_gfx_manifest_key_;
  size_t custom_gfx_manifest_session_id_ = 0;
  JumpToCustomSheetCallback jump_to_custom_sheet_callback_;
  std::string catalog_path_;
  std::string catalog_source_root_;
  std::string catalog_file_stamp_;
  std::string custom_gfx_manifest_stamp_;
  int catalog_family_index_ = 0;
  int catalog_raw_subtype_ = 0;
  ImGuiTextFilter catalog_filter_;
  bool catalog_scroll_to_label_ = false;

  // ============================================================
  // Editor-Level Methods
  // ============================================================
  void HandleEditorShortcuts();
  // Called from inside a panel window: records which sprite editor mode has
  // focus for the next HandleEditorShortcuts().
  void NoteShortcutFocus(SpriteMode mode) {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
      return;
    }
    if (mode == SpriteMode::kVanilla) {
      vanilla_shortcut_focus_ = true;
    } else {
      custom_shortcut_focus_ = true;
    }
  }

  // ============================================================
  // Vanilla Sprite Editor Methods
  // ============================================================
  void SelectVanillaSprite(int sprite_id);
  const zelda3::SpriteOamLayout* CurrentPreviewLayout() const;
  void DrawVanillaSpriteEditor();
  void DrawSpritesList();
  void DrawSpriteCanvas();
  void DrawCurrentSheets(bool use_asset_binding);
  void DrawToolset();

  // ============================================================
  // Custom ZSM Sprite Editor Methods
  // ============================================================
  void DrawCustomSprites();
  void DrawCustomSpritesMetadata();

  // File operations
  void CreateNewZSprite();
  void LoadZsmFile(const std::string& path);
  void SaveZsmFile(const std::string& path);
  void SaveZsmFileAs();
  void EnsureCustomSpritePaths();
  const std::string& GetCurrentZsmPath() const;
  void SetCurrentZsmPath(const std::string& path);

  // Properties panel
  void DrawSpritePropertiesPanel();
  void DrawBooleanProperties();
  void DrawStatProperties();

  // Animation panel
  void DrawAnimationPanel();
  void DrawAnimationList();
  void DrawFrameEditor();
  void UpdateAnimationPlayback(float delta_time);

  // User routines panel
  void DrawUserRoutinesPanel();

  // Project .zsm browser
  void RefreshProjectZsmFiles(bool force = false);
  void DrawProjectZsmBrowser();

  // Canvas rendering & OAM interaction
  void RenderZSpriteFrame(int frame_index);
  void RenderOnionSkinFrame(int frame_index);
  void DrawCustomCanvasToolbar();
  void HandleCanvasOamInteraction(const ImVec2& canvas_origin);
  void HandleSelectedTileKeyboardNudge();
  void DrawZSpriteOnCanvas();

  // Graphics pipeline
  struct PreviewSyncState {
    const zelda3::GameData* owner = nullptr;
    std::array<uint8_t, 8> sheets{};
    std::array<uint64_t, 8> revisions{};
    uint64_t palette_revision = 0;
    bool use_room_palette = false;
    uint16_t room = 0;
    bool valid = false;
    absl::Status graphics_status;
    absl::Status palette_status;
  };
  struct PreviewPipeline {
    PreviewSyncState* sync = nullptr;
    SpriteDrawer* drawer = nullptr;
    std::vector<uint8_t>* gfx_buffer = nullptr;
    gfx::PaletteGroup* palettes = nullptr;
    gui::Canvas* sprite_canvas = nullptr;
    gui::Canvas* sheet_canvas = nullptr;
    uint8_t* sheets = nullptr;
    bool* gfx_buffer_loaded = nullptr;
    bool* preview_needs_update = nullptr;
    absl::Status* graphics_status = nullptr;
    absl::Status* palette_status = nullptr;
    int* selected_sheet_tile_id = nullptr;
  };
  PreviewPipeline Pipeline(bool use_asset_binding);
  void SelectSheetTileFromPicker(int tile_id, bool use_asset_binding);
  void RefreshSpritePreviewGraphics(bool use_asset_binding,
                                    bool force_active_buffer = false);
  void LoadSpriteGraphicsBuffer(bool use_asset_binding = true);
  void LoadSpritePalettes(bool use_asset_binding = true);
  void RenderVanillaSprite(const zelda3::SpriteOamLayout& layout,
                           std::span<const uint8_t> art);
  bool ShouldShowHoverDetails() const;
  void ShowHoverHint(const char* hint) const;
  void DrawHoverDetailsToggle(const char* id_suffix);

  // ============================================================
  // Undo/Redo Helpers
  // ============================================================
  SpriteSnapshot CaptureCurrentSpriteSnapshot() const;
  void RestoreFromSnapshot(const SpriteSnapshot& snapshot);
  void BeginUndoTransaction();
  void CommitUndoTransaction();
  void MarkSpriteMutated();

  // ============================================================
  // Vanilla Sprite State
  // ============================================================
  ImVector<int> active_sprites_;
  int current_sprite_id_ = 0;
  int pending_sprite_tab_ = -1;
  uint8_t current_sheets_[8] = {0x73, 0x74, 0x79, 0x7A, 0x73, 0x73, 0x73, 0x73};
  uint8_t vanilla_sheets_[8] = {0x73, 0x74, 0x79, 0x7A, 0x73, 0x73, 0x73, 0x73};
  bool sheets_loaded_ = false;

  // OAM Configuration for vanilla sprites
  struct OAMConfig {
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t tile = 0;
    uint8_t palette = 0;
    uint8_t priority = 0;
    bool flip_x = false;
    bool flip_y = false;
  };
  OAMConfig oam_config_;
  gfx::Bitmap oam_bitmap_;
  gfx::Bitmap vanilla_preview_bitmap_;
  bool vanilla_preview_needs_update_ = true;

  // ============================================================
  // Custom ZSM Sprite State
  // ============================================================
  std::vector<zsprite::ZSprite> custom_sprites_;
  std::vector<std::string> custom_sprite_paths_;
  int current_custom_sprite_index_ = -1;
  bool zsm_dirty_ = false;
  std::set<int> dirty_sprite_indices_;
  bool sprite_bindings_pending_ = false;

  // Animation playback state
  bool animation_playing_ = false;
  bool vanilla_shortcut_focus_ =
      false;  // vanilla sprite panel focused this frame
  bool custom_shortcut_focus_ =
      false;  // custom sprite panel focused this frame
  int current_frame_ = 0;
  int current_animation_index_ = 0;
  float frame_timer_ = 0.0f;
  float last_frame_time_ = 0.0f;

  // UI state
  int selected_routine_index_ = -1;
  int selected_tile_index_ = -1;
  bool show_tile_grid_ = true;
  bool show_hover_details_ = false;
  bool snap_to_8px_grid_ = true;
  bool show_onion_skin_ = false;
  bool show_hitbox_overlay_ = false;

  // Interactive canvas OAM drag state
  bool dragging_oam_tile_ = false;
  int drag_tile_index_ = -1;
  bool drag_moved_ = false;
  ImVec2 drag_start_mouse_{0.0f, 0.0f};
  uint8_t drag_tile_start_x_ = 0;
  uint8_t drag_tile_start_y_ = 0;
  SpriteSnapshot drag_before_snapshot_;

  // Project .zsm file browser cache
  std::vector<std::string> project_zsm_files_;
  std::string project_zsm_scan_key_;
  bool project_zsm_scanned_ = false;
  ImGuiTextFilter project_zsm_filter_;

  // Sprite preview bitmap (rendered from OAM tiles)
  gfx::Bitmap sprite_preview_bitmap_;
  bool preview_needs_update_ = true;
  gfx::Bitmap onion_skin_bitmap_;
  int onion_skin_frame_ = -1;
  int onion_skin_sprite_index_ = -1;

  // ============================================================
  // Graphics Pipeline State
  // ============================================================
  SpriteDrawer sprite_drawer_;
  std::vector<uint8_t> sprite_gfx_buffer_;  // 8BPP combined sheets buffer
  gfx::PaletteGroup sprite_palettes_;       // Loaded sprite palettes
  bool gfx_buffer_loaded_ = false;
  SpriteDrawer vanilla_sprite_drawer_;
  std::vector<uint8_t> vanilla_gfx_buffer_;
  // The selected sprite's own art, over a copy of the sheets above.
  zelda3::SpritePreviewResourceCache vanilla_preview_resources_;
  std::vector<uint8_t> vanilla_preview_gfx_;
  gfx::PaletteGroup vanilla_palettes_;
  bool vanilla_gfx_buffer_loaded_ = false;
  std::array<gfx::Bitmap, 8> external_sheet_previews_;
  PreviewSyncState vanilla_sync_;
  PreviewSyncState custom_sync_;
  int selected_sheet_tile_id_ = -1;
  int vanilla_selected_sheet_tile_id_ = -1;
  SpriteMode active_mode_ = SpriteMode::kVanilla;
  uint64_t rom_reload_generation_ = 0;

  // ============================================================
  // Spriteset-aware preview
  // ============================================================
  // Slots 0-3 take the static sprite sheets and slots 4-7 a spriteset's
  // values + 0x73, as the game loads them (zelda3/sprite/sprite_sheet_slots).
  void DrawSpritesetPicker(bool use_asset_binding);
  void ApplySpritesetToSheets(int spriteset, bool use_asset_binding);
  void DrawFrameTileWarnings();
  void DrawFrameOwnership(bool custom);
  void DrawGameplayChecks();
  struct GameplayReview;
  std::shared_ptr<GameplayReview> gameplay_review_;
  uint16_t ownership_room_ = 0;
  uint8_t ownership_actor_ = 0;
  int ownership_world_ = 0;
  std::array<char, 1024> ownership_frame_path_{};
  std::string ownership_snapshot_;
  uint64_t ownership_generation_ = 0;
  absl::Status OpenSelectedOamGraphics();
  absl::Status graphics_context_status_;
  int preview_spriteset_ = 0;
  bool preview_direct_room_row_ = false;
  std::string preview_assignment_root_;
  uint16_t preview_room_ = 0;
  bool preview_use_room_palette_ = false;
  std::optional<gfx::PaletteGroup> room_palette_cache_;
  int room_palette_cache_room_ = -1;
  std::optional<std::map<int, zelda3::OverworldAreaGfxInfo>> usage_areas_;
  std::optional<std::map<int, zelda3::RoomGfxInfo>> usage_rooms_;
  const Rom* usage_rom_ = nullptr;
  std::string tile_check_key_;
  std::vector<zelda3::SpriteTileIssue> tile_issues_;
  size_t tile_check_count_ = 0;
  std::array<char, 16384> routine_code_buffer_{};

  // ============================================================
  // Canvas
  // ============================================================
  gui::Canvas sprite_canvas_{"SpriteCanvas", ImVec2(0x200, 0x200),
                             gui::CanvasGridSize::k32x32};

  gui::Canvas graphics_sheet_canvas_{"GraphicsSheetCanvas",
                                     ImVec2(0x80 * 2 + 2, 0x40 * 8 + 2),
                                     gui::CanvasGridSize::k16x16};

  gui::Canvas vanilla_sprite_canvas_{
      "VanillaSpriteCanvas", ImVec2(0x200, 0x200), gui::CanvasGridSize::k32x32};

  gui::Canvas vanilla_sheet_canvas_{"VanillaGraphicsSheetCanvas",
                                    ImVec2(0x80 * 2 + 2, 0x40 * 8 + 2),
                                    gui::CanvasGridSize::k16x16};

  // ============================================================
  // Undo State
  // ============================================================
  bool undo_snapshot_pending_ = false;
  bool sprite_mutated_this_frame_ = false;
  SpriteSnapshot undo_before_snapshot_;

  // ============================================================
  // Common State
  // ============================================================
  absl::Status status_;
  std::unique_ptr<ActorReview> actor_review_;
  Rom* rom_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SPRITE_EDITOR_H
