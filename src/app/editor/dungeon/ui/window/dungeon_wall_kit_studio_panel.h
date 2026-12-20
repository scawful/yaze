#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "app/editor/dungeon/dungeon_room_composite.h"
#include "zelda3/dungeon/expanded_pattern_document.h"

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/system/session/background_command_task.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "core/custom_gfx_wall_kit.h"
#include "core/project.h"
#include "zelda3/dungeon/door_frame_document.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_action_review.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_joint_inspector.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"

namespace yaze {
class Rom;
namespace editor {

class CustomGfxPreviewCache;
class DungeonCanvasViewer;
class DungeonProjectWallKitController;
struct DungeonWallKitStudioPanelTestPeer;

// Unified Dungeon Wall-Kit Preview, Pattern Manipulation, Kit Staging & Room
// Integrity Studio panel:
//   - Tab 1 (Wall-Kit & Styles): Live WKPM v1 / WSR1 inspection, read-only
//     Auto / Vanilla / Force Profile [1..N] canvas auditioning, and generic
//     project wall_profiles.json / styles.json discovery & room assignment.
//   - Tab 2 (Patterns): Interactive 2D tile-matrix editor for *.words.json
//     wall profiles (straight walls, outer corners, inner corners, diagonals,
//     trim) with live room tile rendering, 1-click Outer<->Inner corner swap,
//     NW->SW/NE/SE quad mirroring, live read-only canvas preview, Save, and
//     async profile rebuild.
//   - Tab 3 (Stage Kit): Browse project dungeon_kits assets in
//     yaze_editable_manifest.json and scaffold/stage brand-new wall GFX types
//     (cloning .words.json + editable 3BPP sheets + optional profile/room
//     registration).
//   - Tab 4 (Integrity & Stairs): 4-slot staircase destination + reciprocity
//     audit across all 296 rooms with 1-click return-room repair (Undo-backed),
//     incoming staircase browser, pit/holewarp safety audit, and custom
//     collision summary & overlay toggle.
class DungeonWallKitStudioPanel : public WindowContent {
  friend struct DungeonWallKitStudioPanelTestPeer;

 public:
  DungeonWallKitStudioPanel();
  ~DungeonWallKitStudioPanel() override;

  std::string GetId() const override { return "dungeon.wall_kit_studio"; }
  std::string GetDisplayName() const override {
    return "Wall-Kit & Room Studio";
  }
  std::string GetIcon() const override { return ICON_MD_AUTO_FIX_HIGH; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 46; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override;
  float GetPreferredHeight() const override;

  void Draw(bool* p_open) override;
  // Ends any kit try-on so a closed panel leaves no preview on the room.
  void OnClose() override;

  void SetRom(Rom* rom) {
    if (rom_ != rom) {
      rom_ = rom;
      action_review_ = {};
      header_fallback_cache_.clear();
      stair_slot_uses_cache_.clear();
      audit_dirty_ = true;
      InvalidateWallKitMetadataCache();
      InvalidateKitProfileCache();
      ClearLiveKitPalettePreview(nullptr);
      kit_palette_doc_.reset();
      kit_palette_dirty_ = false;
      kit_palette_room_id_ = -1;
      selected_palette_kit_id_.clear();
      kit_palette_status_.clear();
    }
  }
  void SetProject(project::YazeProject* project) {
    if (project_ != project) {
      project_ = project;
      action_review_ = {};
      manifest_scanned_ = false;
      stair_slot_uses_cache_.clear();
      audit_dirty_ = true;
    }
  }
  void SetProjectWallKitController(
      DungeonProjectWallKitController* controller) {
    project_wall_kits_ = controller;
  }
  void SetRooms(DungeonRoomStore* rooms) {
    rooms_ = rooms;
    audit_dirty_ = true;
    stair_slot_uses_cache_.clear();
  }
  DungeonRoomStore* rooms() const { return rooms_; }
  void SetCurrentRoomId(int room_id) {
    if (current_room_id_ != room_id) {
      EndPlacedPreview();
      current_room_id_ = room_id;
      action_review_ = {};
      audit_dirty_ = true;
      edit_status_.clear();
    }
  }
  void SetCanvasViewer(DungeonCanvasViewer* viewer) { canvas_viewer_ = viewer; }
  void SetMetadataEditCallback(
      std::function<absl::Status(int, const RoomMetadataEdit&)> callback) {
    on_metadata_edit_ = std::move(callback);
  }
  void SetJumpToRoomCallback(std::function<void(int)> callback) {
    on_jump_to_room_ = std::move(callback);
  }
  void SetPreviewChangedCallback(std::function<void(int)> callback) {
    on_preview_changed_ = std::move(callback);
  }
  void InvalidateAuditCache() {
    audit_dirty_ = true;
    stair_slot_uses_cache_.clear();
    InvalidateWallKitMetadataCache();
  }
  void InvalidateWallKitMetadataCache() {
    wall_kit_metadata_cache_valid_ = false;
  }
  size_t wall_kit_metadata_load_count_for_testing() const {
    return wall_kit_metadata_load_count_;
  }

  const zelda3::ExpandedEntityCatalog* ExpandedPreviewForRoom(int room) const {
    return placed_preview_active_ && placed_ && placed_->room_id == room
               ? expanded_preview_
               : nullptr;
  }
  // Called before "Save pattern" publishes to the code checkout; a non-OK
  // status cancels the publish and is shown in the pattern status line.
  void SetBeforeSourcePublish(std::function<absl::Status()> callback) {
    before_source_publish_ = std::move(callback);
  }
  void SetSourcePublishedCallback(std::function<void()> callback) {
    on_source_published_ = std::move(callback);
  }
  void SetUndoManager(UndoManager* manager) { undo_manager_ = manager; }
  void OpenPlacedPattern(int room_id, bool door, size_t index);
  nlohmann::json DescribePlacedPattern() const;
  nlohmann::json DoorColorOptions(int room_id);
  absl::Status StageDoorColor(const nlohmann::json& packet);
  absl::Status AcceptDoorColor();
  void CancelDoorColor();
  absl::Status LoadPlacedNativeReview(const std::string& path);
  absl::Status ChangePlacedCell(int room, bool door, size_t placement,
                                size_t cell, uint16_t expected, uint16_t word,
                                bool local);
  bool HasFrameChanges() const;
  absl::Status SavePlacedFrame();
  // Publishes staged "Save pattern" updates after the before-publish check.
  absl::Status PublishConfirmedFrameSave(
      const std::vector<core::SourceArtifactUpdate>& changes);
  // Describes which rooms and code-checkout files a pattern save changes.
  std::string DescribeFrameSave(
      const std::vector<core::SourceArtifactUpdate>& changes) const;
  absl::StatusOr<std::vector<core::SourceArtifactUpdate>> FrameChanges() const;
  void AcceptFrameChanges(
      const std::vector<core::SourceArtifactUpdate>& changes);
  absl::Status SaveWordsFile();
  absl::Status LoadKitPaletteById(std::string_view kit_id);
  absl::Status SaveKitPalette();
  absl::Status RebuildProfiles();
  absl::Status StageWallKit();
  absl::StatusOr<std::optional<zelda3::DungeonStyleManifest::RoomAssignment>>
  FindWallProfileRoomOwner(int room_id) const;
  void PollBackgroundTask();
  absl::Status WaitForBackgroundTask();

  const zelda3::DungeonWallWordsFile& words_file() const { return words_file_; }
  const std::string& pattern_status() const { return pattern_status_; }
  bool pattern_status_is_error() const { return pattern_status_is_error_; }
  const std::optional<zelda3::KitPaletteDocument>& kit_palette_doc() const {
    return kit_palette_doc_;
  }
  bool kit_palette_dirty() const { return kit_palette_dirty_; }
  const std::string& kit_palette_status() const { return kit_palette_status_; }
  bool kit_palette_status_is_error() const {
    return kit_palette_status_is_error_;
  }
  const std::string& stage_status() const { return stage_status_; }
  bool stage_status_is_error() const { return stage_status_is_error_; }
  bool cli_task_active() const { return cli_task_active_; }

  void SelectJointCell(int tile_x, int tile_y);
  void SetJointLayerFilter(zelda3::WallJointLayerFilter filter);
  void SetJointPreviewRadius(int radius);
  void OpenJointInspectorTab() { studio_page_ = StudioPage::JointInspector; }
  void InspectCurrentJoint(zelda3::Room& room, bool scan_usage = false);
  bool NavigateJointToPatternEditor(zelda3::Room& room);
  const std::optional<zelda3::WallJointInspectResult>& joint_result() const {
    return joint_result_;
  }
  const std::string& joint_error() const { return joint_error_; }
  int joint_tile_x() const { return joint_tile_x_; }
  int joint_tile_y() const { return joint_tile_y_; }
  uint16_t selected_class_id() const { return selected_class_id_; }
  int selected_pattern_cell_index() const {
    return selected_pattern_cell_index_;
  }
  bool is_walls_pattern_target() const {
    return pattern_target_ == PatternStudioTarget::kWalls;
  }

 private:
  struct PlacedPattern {
    int room_id = -1;
    int x = 0;
    int y = 0;
    std::string title;
    std::string affected_rooms;
    std::set<int> assigned_rooms;
    std::set<int> reference_rooms;
    std::map<int, bool> reference_cache;
    std::set<uint32_t> source_addresses;
    int next_reference_room = -1;
    std::vector<uint8_t> collision;
    uint64_t collision_revision = 0;
    std::string role;
    std::optional<uint16_t> native_offset;
    std::string profile_name, kit_name, graphics_owner;
    std::string project_file, project_code_folder;
    int object_id = -1;
    bool door = false;
    struct ColorReview {
      int from;
      int to;
      bool after;
      nlohmann::json source;
    };
    std::optional<ColorReview> review;
    size_t index = 0;
    bool room_copy = false;
    bool can_copy = false;
    bool wall = false;
    int custom_subtype = -1;
    std::vector<zelda3::ProjectWallKitResolver::GraphicsRoute> graphics_routes;
    std::string graphics_error;
    std::map<int, std::set<int>> entrance_maps;
    bool entrance_maps_loaded = false;
    nlohmann::json native_review;
    uint64_t usage_revision = 0;
    int usage_character = -1;
    std::string usage_report;
    std::string binding_error;
    std::optional<zelda3::DungeonTilePatterns> native_source;
    std::filesystem::path native_build_source;
    std::optional<zelda3::DoorFrameDocument> frame;
    std::optional<zelda3::ExpandedPatternDocument> expanded;
    zelda3::ResolvedTilePatternGrid tiles;
    std::vector<uint16_t> original;
    zelda3::ResolvedTilePatternGrid& grid() {
      return expanded ? expanded->grid : frame ? frame->grid : tiles;
    }
    const std::vector<uint16_t>& baseline() const {
      return expanded ? expanded->original : frame ? frame->original : original;
    }
  };
  nlohmann::json PlacedGraphics(const zelda3::Room& room) const;
  void DrawPlacedGraphics(zelda3::Room& room);
  void BindPlacedPattern(int room_id, bool door, size_t index, bool preview);
  nlohmann::json DoorColorSource();
  void DrawDoorReview(zelda3::Room& room);
  void DrawPlacedPattern(zelda3::Room& room);
  void DrawPlacedRoomPreview(zelda3::Room& room);
  void DrawPlacedTiles(zelda3::Room& room);
  void ApplyPlacedWords(zelda3::Room& room, bool show_changes,
                        const std::map<uint32_t, uint16_t>& native_overrides);
  void DrawAffectedRoom(zelda3::Room& room);
  bool RoomReferencesPlacedPattern(const zelda3::Room& room);
  int affected_room_id_ = -1;
  std::unique_ptr<zelda3::Room> affected_preview_;
  RoomCompositeOutput affected_composite_;

 public:
  void SetGraphicsEntranceCallbacks(std::function<int()> current,
                                    std::function<void(int)> set) {
    current_graphics_entrance_ = std::move(current);
    set_graphics_entrance_ = std::move(set);
  }
  using OpenCustomAsset =
      std::function<absl::Status(int, const zelda3::RoomObject&)>;
  void SetOpenCustomAsset(OpenCustomAsset open) {
    open_custom_asset_ = std::move(open);
  }
  void SetPreviewEntranceResolver(std::function<uint8_t(int)> resolve) {
    preview_entrance_ = std::move(resolve);
  }

 private:
  std::function<int()> current_graphics_entrance_;
  std::function<void(int)> set_graphics_entrance_;
  int requested_graphics_entrance_ = -1;
  OpenCustomAsset open_custom_asset_;
  std::function<uint8_t(int)> preview_entrance_;
  void RefreshPlacedPreview(zelda3::Room& room);
  void EndPlacedPreview();
  absl::Status SetFrameWord(size_t index, uint16_t word);
  std::shared_ptr<PlacedPattern> placed_;
  UndoManager* undo_manager_ = nullptr;
  std::function<void()> on_source_published_;
  std::function<absl::Status()> before_source_publish_;
  const zelda3::ExpandedEntityCatalog* expanded_preview_ = nullptr;
  const zelda3::ExpandedEntityCatalog* previous_catalog_ = nullptr;
  int placed_zoom_ = 2;
  enum class StudioPage {
    Gallery,
    Placement,
    Palette,
    Patterns,
    Stage,
    Integrity,
    JointInspector
  };
  StudioPage studio_page_ = StudioPage::Gallery;
  bool placed_preview_active_ = false;
  bool placed_item_indicators_ = false;
  bool prior_item_indicators_ = true;
  zelda3::Room::WallKitPreviewMode previous_mode_ =
      zelda3::Room::WallKitPreviewMode::kAuto;
  std::map<uint32_t, uint16_t> prior_tile_overrides_;
  uint8_t previous_profile_id_ = 0;
  std::optional<zelda3::CompiledWallProfile> previous_custom_profile_;
  enum class PatternStudioTarget : uint8_t {
    kWalls = 0,
    kDoors = 1,
    kObjects = 2,
  };
  enum class KitGalleryFilter : uint8_t {
    kAll = 0,
    kInUse = 1,
    kHasWords = 2,
    kUnassigned = 3,
  };

  void SyncProjectManifests(bool force = false);
  void LoadManifestPath(const std::filesystem::path& path);
  void LoadWordsFilePath(const std::filesystem::path& path);
  std::vector<std::string> BuildStageTemplateIds() const;
  bool HasRebuildScript() const;
  std::string WordsFileStemForItem(size_t item_index) const;
  void BuildGalleryItems();
  void InvalidateKitProfileCache();
  void RetireGalleryBitmaps();
  absl::Status AssignKitOrProfileToRoom(int room_id, std::string_view kit_id,
                                        std::string_view profile_name,
                                        std::string_view words_file_rel = "");
  void RefreshRoomAudits();
  const zelda3::Room* LookupRoomForAudit(int room_id);
  zelda3::RoomStairSlotUsesResolution LookupRoomStairSlotUsesForAudit(
      int room_id, const std::set<uint8_t>& warp_tags);
  void ApplyWallKitPreview(zelda3::Room& room,
                           zelda3::Room::WallKitPreviewMode mode,
                           uint8_t forced_profile_id);
  void ApplyLiveWordsPreview(zelda3::Room& room);
  void ApplyLiveTilePatternOverrides(zelda3::Room& room);
  void ClearLiveTilePatternOverrides(zelda3::Room& room);

  void DrawWallKitTab(zelda3::Room& room);
  void DrawKitPaletteTab(zelda3::Room& room);
  void SyncKitPaletteForRoom(int room_id);
  void ApplyLiveKitPalettePreview(zelda3::Room& room);
  void ClearLiveKitPalettePreview(zelda3::Room* room);
  void SetSelectedPaletteWordIndex(int index);
  void DrawPatternEditorTab(zelda3::Room& room);
  void DrawWallsPatternSubtab(zelda3::Room& room);
  void DrawDoorsPatternSubtab(zelda3::Room& room);
  void DrawObjectsPatternSubtab(zelda3::Room& room);
  void DrawStageAsmBar(zelda3::Room& room);
  void DrawPatternMatrixAndInspector(
      zelda3::Room& room,
      const std::vector<zelda3::ResolvedTilePatternCell>& cells, int cols,
      int rows, bool column_major,
      const std::function<void(size_t cell_idx, uint16_t next_word)>&
          on_word_changed,
      const std::function<void(size_t cell_idx)>& on_revert_cell = {},
      bool reserve_floor = false);
  void DrawStageKitTab(zelda3::Room& room);
  void DrawIntegrityTab(zelda3::Room& room);
  void DrawJointInspectorTab(zelda3::Room& room);
  void DrawActionReview(zelda3::Room& room);
  void DrawRoomTilePickerPopup(
      zelda3::Room& room, uint16_t current_word,
      const std::function<void(uint16_t next_word)>& on_pick);

  // Kit gallery (Wall-Kit tab): unified cards from yaze_editable_manifest.json
  // and ProjectWallKitResolver (.kit.json / wall_profiles.json) with composite
  // wall-corner previews, thumbnails, usage, and read-only room try-on.
  struct GalleryKitItem {
    std::string id;
    std::string label;
    std::string kit_name;
    std::string profile_name;
    std::optional<size_t> asset_index;
    bool from_resolver = false;
  };
  struct KitGalleryEntry {
    std::optional<core::WallKitPreviewSource> source;
    std::string load_error;
    bool profile_attempted = false;
    std::optional<zelda3::WallKitRoomProfile> resolved_profile;
    std::string profile_load_error;
    gfx::Bitmap corner_bitmap;
    int corner_room_id = -1;
    uint64_t corner_gfx_rev = 0;
    int corner_variant = -2;
    bool corner_has_words = false;
    std::vector<gfx::Bitmap> sheet_bitmaps;
    bool sheet_bitmaps_built = false;
  };
  KitGalleryEntry& GalleryEntry(size_t item_index);
  void EnsureCornerPreviewBitmap(const zelda3::Room& room, size_t item_index,
                                 KitGalleryEntry& entry);
  void ClearKitGallery();
  void DrawKitGallery(zelda3::Room& room);
  void DrawKitPaletteEditor(const core::CustomGfxAsset& asset);
  absl::Status BeginKitPaletteEdit(const core::CustomGfxAsset& asset,
                                   const std::string& key);
  absl::Status SaveKitPaletteEdit();

  struct KitPaletteEdit {
    std::string asset_id;
    std::string key;
    std::array<uint16_t, 16> original;
    std::array<uint16_t, 16> colors;
    bool publishing = false;
  };
  std::optional<KitPaletteEdit> kit_palette_edit_;
  void DrawKitCard(zelda3::Room& room, size_t item_index, float width);
  void DrawKitTryOnBanner(zelda3::Room& room);
  void DrawOverlayBadge(zelda3::Room& room);
  void StartKitTryOn(zelda3::Room& room, size_t item_index);
  void ApplyKitTryOn(zelda3::Room& room);
  void StopKitTryOn(zelda3::Room& room);
  void RefreshOverlayInfo(const zelda3::Room& room);
  const absl::StatusOr<std::optional<zelda3::DungeonWallKitMetadata>>&
  GetOrLoadWallKitMetadata();

  Rom* rom_ = nullptr;
  project::YazeProject* project_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  DungeonCanvasViewer* canvas_viewer_ = nullptr;
  int current_room_id_ = -1;

  std::function<absl::Status(int, const RoomMetadataEdit&)> on_metadata_edit_;
  std::function<void(int)> on_jump_to_room_;
  std::function<void(int)> on_preview_changed_;

  // Generic discovered style/wall-profile JSON manifests.
  bool manifest_scanned_ = false;
  std::string bound_code_folder_;
  std::vector<std::filesystem::path> discovered_manifests_;
  int selected_manifest_index_ = -1;
  zelda3::DungeonStyleManifest manifest_;
  std::array<char, 512> manifest_path_buf_{};
  std::string manifest_status_;
  bool manifest_status_is_error_ = false;

  // Pattern Editor state (*.words.json manipulation).
  std::vector<std::filesystem::path> discovered_words_files_;
  int selected_words_index_ = -1;
  zelda3::DungeonWallWordsFile words_file_;
  std::array<char, 512> words_path_buf_{};
  uint16_t selected_class_id_ = 0x100;
  int selected_word_index_ = 0;
  int copy_source_class_index_ = 0;
  bool auto_live_preview_ = true;
  int tile_picker_slot_ = 6;
  std::string pattern_status_;
  bool pattern_status_is_error_ = false;
  // "Save pattern" stages the exact source updates, asks for confirmation,
  // then publishes those same updates.
  std::optional<std::vector<core::SourceArtifactUpdate>> pending_frame_save_;
  std::string pending_frame_save_message_;
  PatternStudioTarget pattern_target_ = PatternStudioTarget::kWalls;
  zelda3::DoorDirection selected_door_dir_ = zelda3::DoorDirection::North;
  zelda3::DoorType selected_door_type_ = zelda3::DoorType::NormalDoor;
  int16_t selected_object_id_ = 0x001;
  std::array<char, 64> object_filter_buf_{};
  int selected_pattern_cell_index_ = 0;
  int live_pattern_room_id_ = -1;
  std::map<uint32_t, uint16_t> live_pattern_word_overrides_;
  std::array<char, 512> staged_asm_path_buf_{};
  bool show_staged_asm_preview_ = false;

  // Stage New Wall GFX Type state (CustomGfxManifest dungeon_kits + stager).
  std::optional<core::CustomGfxManifest> custom_gfx_manifest_;
  std::optional<zelda3::ProjectWallKitResolver> project_wall_kit_resolver_;
  std::vector<size_t> dungeon_kit_asset_indices_;
  std::vector<GalleryKitItem> gallery_items_;
  std::array<char, 64> kit_filter_buf_{};
  int gallery_room_id_ = -1;
  std::string gallery_selection_;
  KitGalleryFilter kit_gallery_filter_ = KitGalleryFilter::kAll;
  std::array<char, 64> stage_new_id_buf_{};
  std::array<char, 128> stage_label_buf_{};
  int stage_template_index_ = 0;
  bool stage_register_profile_ = false;
  bool stage_assign_current_room_ = false;
  std::string stage_status_;
  bool stage_status_is_error_ = false;

  // Kit gallery and try-on preview. The try-on only sets render-time
  // overrides on the Room; it never writes the ROM or marks the room dirty.
  std::map<size_t, KitGalleryEntry> kit_gallery_;
  std::unique_ptr<CustomGfxPreviewCache> kit_thumb_cache_;
  std::optional<size_t> try_on_item_;
  int try_on_room_id_ = -1;
  int try_on_variant_ = -1;  // -1 = kit's own palettes
  bool try_on_words_applied_ = false;
  std::vector<std::string> try_on_notes_;
  zelda3::Room::WallKitPreviewMode try_on_prior_mode_ =
      zelda3::Room::WallKitPreviewMode::kAuto;
  uint8_t try_on_prior_forced_id_ = 0;
  std::optional<zelda3::WallKitRoomProfile> try_on_prior_custom_profile_;
  std::optional<zelda3::WallKitRoomProfile> try_on_prior_fallback_;

  // Project dungeon_tile_patterns overlay badge for the open room.
  int overlay_room_id_ = -1;
  size_t overlay_object_count_ = 0;
  const void* overlay_source_ = nullptr;
  std::string overlay_file_name_;
  std::string overlay_error_;
  std::vector<int> overlay_changed_objects_;

  // Shared async CLI runner for profile rebuild & kit staging scripts.
  BackgroundCommandTask cli_task_;
  std::string cli_task_label_;
  bool cli_task_active_ = false;
  bool cli_task_reload_after_ = false;

  // Cached WKPM / WSR1 metadata parsed from `rom_`, keyed by ROM identity,
  // loaded state, size, object-tile revision, and palette dispatch bytes.
  struct WallKitMetadataCacheKey {
    const Rom* rom = nullptr;
    bool is_loaded = false;
    size_t size = 0;
    uint64_t object_tile_revision = 0;
    std::array<uint8_t, 6> dispatch_bytes{};
    bool has_dispatch_bytes = false;

    bool operator==(const WallKitMetadataCacheKey& other) const = default;
  };
  bool wall_kit_metadata_cache_valid_ = false;
  WallKitMetadataCacheKey wall_kit_metadata_cache_key_{};
  absl::StatusOr<std::optional<zelda3::DungeonWallKitMetadata>>
      wall_kit_metadata_cache_ =
          std::optional<zelda3::DungeonWallKitMetadata>(std::nullopt);
  size_t wall_kit_metadata_load_count_ = 0;

  // Cached per-room integrity audits and lazy header fallback for unloaded
  // rooms.
  bool audit_dirty_ = true;
  std::vector<std::unique_ptr<zelda3::Room>> header_fallback_cache_;
  struct CachedRoomStairSlotUses {
    bool populated = false;
    zelda3::RoomStairSlotUsesResolution result;
  };
  std::vector<CachedRoomStairSlotUses> stair_slot_uses_cache_;
  std::set<uint8_t> stair_slot_uses_cache_warp_tags_;
  zelda3::RoomStairAuditReport stair_audit_;
  // Why stair slot use is unknown for the current room; empty when known.
  // While set, no slot offers a Fix.
  std::string stair_slot_use_error_;
  zelda3::RoomPitAuditReport pit_audit_;
  std::vector<zelda3::RoomConstructionFinding> construction_findings_;
  int custom_collision_count_ = 0;

  DungeonProjectWallKitController* project_wall_kits_ = nullptr;
  std::optional<zelda3::KitPaletteDocument> kit_palette_doc_;
  std::string selected_palette_kit_id_;
  bool kit_palette_dirty_ = false;
  int kit_palette_room_id_ = -1;
  int kit_palette_live_preview_room_id_ = -1;
  int selected_palette_word_index_ = 0;
  std::array<char, 16> kit_palette_hex_buf_{};
  std::string kit_palette_status_;
  bool kit_palette_status_is_error_ = false;

  std::string edit_status_;
  bool edit_status_is_error_ = false;

  // Read-only Joint Inspector page state.
  int joint_tile_x_ = 26;
  int joint_tile_y_ = 10;
  zelda3::WallJointLayerFilter joint_layer_filter_ =
      zelda3::WallJointLayerFilter::kAuto;
  int joint_preview_radius_ = 4;
  struct JointInspectCacheKey {
    const Rom* rom = nullptr;
    int room_id = -1;
    int tile_x = -1;
    int tile_y = -1;
    uint8_t layer = 0;
    int radius = 0;
    uint64_t rom_revision = 0;
    uint8_t preview_mode = 0;
    uint8_t forced_profile_id = 0;
    bool scan_usage = false;
    std::string code_folder;

    bool operator==(const JointInspectCacheKey& other) const = default;
  };
  bool joint_cache_valid_ = false;
  JointInspectCacheKey joint_cache_key_{};
  std::optional<zelda3::WallJointInspectResult> joint_result_;
  std::string joint_error_;
  // Session-only review notes never enter the project's dirty/save lifecycle.
  struct ActionReviewState {
    int room = -1;
    zelda3::DungeonActionPlan plan;
    std::array<char, 192> action{};
    std::array<char, 128> cost{};
    std::optional<zelda3::DungeonActionReview> before;
    std::optional<zelda3::DungeonActionReview> latest;
    std::string error;
  } action_review_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_
