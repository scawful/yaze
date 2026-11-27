#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_WORLD_ATLAS_PANEL_H
#define YAZE_APP_EDITOR_ORACLE_PANELS_WORLD_ATLAS_PANEL_H

#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/editor/oracle/planning_rom_change_tracker.h"
#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "core/hack_manifest.h"
#include "imgui/imgui.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct GameData;
class Overworld;
}  // namespace zelda3
}  // namespace yaze

namespace yaze::editor {

/**
 * @class WorldAtlasPanel
 * @brief Zoomable, viewport-culled at-a-glance world & dungeon atlas explorer
 *        reading planning_board atlas/index.json, pins.json, and atlas.json.
 */
class WorldAtlasPanel : public WindowContent {
 public:
  static constexpr size_t kMaxCachedTextures = 96;

  enum class ViewMode {
    kIsland = 0,
    kKalyxo,
    kAbyss,
    kSpecial,
    kDungeons,
  };

  enum class SelectionKind {
    kNone = 0,
    kArea,
    kRoom,
    kMarker,
    kPin,
  };

  WorldAtlasPanel();
  ~WorldAtlasPanel() override;

  std::string GetId() const override { return "oracle.world_atlas"; }
  std::string GetDisplayName() const override { return "World Atlas"; }
  std::string GetIcon() const override { return ICON_MD_PUBLIC; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  std::string GetWorkflowGroup() const override { return "Planning"; }
  std::string GetWorkflowDescription() const override {
    return "Explore Oracle world maps, dungeon clusters, markers, and pins";
  }
  float GetPreferredWidth() const override { return 980.0f; }

  void Draw(bool* p_open) override;
  void OnClose() override;

  // Pure responsive sizing helpers for canvas headers and tile badges.
  static float ComputeCanvasHeaderFontSize(float base_font_size, float zoom);
  static ImVec2 ComputeBadgeSize(const ImVec2& text_size, float base_font_size);

  // Test & programmatic helpers
  void LoadFromDirectory(const std::filesystem::path& dir);
  const PlanningBoardSnapshot& snapshot() const { return snapshot_; }
  ViewMode view_mode() const { return view_mode_; }
  float zoom() const { return zoom_; }
  ImVec2 pan() const { return pan_; }
  size_t cached_texture_count() const { return tile_cache_.size(); }
  const std::string& active_beat_filter() const { return beat_filter_id_; }
  bool pending_work_only() const { return pending_work_only_; }
  void SetPendingWorkOnly(bool enabled) {
    pending_work_only_ = enabled;
    if (initialized_) {
      RebuildPendingWorkSets();
    }
  }
  bool IsOverworldMapPending(int map_id) const {
    return pending_maps_.contains(map_id);
  }
  bool IsDungeonRoomPending(const std::string& room_hex) const {
    return pending_rooms_.contains(room_hex);
  }
  size_t pending_pin_count() const;
  void SetViewMode(ViewMode mode, bool fit_now = true);

 private:
  struct CachedTile {
    std::unique_ptr<gfx::Bitmap> bitmap;
    std::list<std::string>::iterator lru_it;
    bool load_failed = false;
  };

  struct LayerVisibility {
    bool pins = true;
    bool labels = true;
    bool entrances = true;
    bool holes = true;
    bool warps = true;
    bool secrets = true;
    bool chests = true;
    bool npcs = true;
    bool bosses = true;
    bool hearts = true;
    bool enemies = false;
    bool objects = false;
    bool items = false;
  };

  void EnsureInitialized();
  void SyncWithLiveRom();
  bool IsLiveRomActive() const;
  void RefreshFromBoard();
  void ConsumeBridgeRequests();
  void RebuildDungeonLayout();
  void RebuildBeatHighlightSets();
  void RebuildPendingWorkSets();

  gfx::TextureHandle CacheBitmapInLru(const std::string& cache_key,
                                      std::unique_ptr<gfx::Bitmap> bmp);
  gfx::TextureHandle AcquireTileTexture(const std::string& rel_path,
                                        int* decodes_remaining);
  gfx::TextureHandle AcquireLiveOverworldTexture(int map_id,
                                                 int* decodes_remaining);
  gfx::TextureHandle AcquireLiveRoomTexture(int room_id,
                                            int* decodes_remaining);
  void ReleaseAllTileTextures();

  std::string ViewModeKey() const;
  void ComputeStageBounds(ImVec2* min_out, ImVec2* max_out) const;
  void CenterOnStagePoint(float stage_x, float stage_y, float target_zoom);
  void FocusOverworldMapId(int map_id);
  void FocusDungeonRoomId(int room_id);
  void FocusPinId(const std::string& pin_id);

  bool IsLayerEnabled(const std::string& layer) const;
  bool StageToWorldPixel(float sx, float sy, std::string* world_out,
                         float* wx_out, float* wy_out) const;
  bool WorldToStagePixel(const std::string& world, float wx, float wy,
                         float* sx_out, float* sy_out) const;

  void DrawToolbar();
  void DrawLayersPopover();
  void DrawWorkflowMenuPopup();
  void DrawOptionsPopup();
  void DrawCanvas();
  void DrawInspector();
  void DrawPinComposerModal();

  std::filesystem::path board_dir_;
  PlanningBoardSnapshot snapshot_;
  core::HackManifest* manifest_ = nullptr;
  bool initialized_ = false;
  uint64_t bridge_serial_ = 0;
  std::unique_ptr<zelda3::Overworld> live_overworld_;
  PlanningRomChangeTracker rom_changes_;
  const zelda3::GameData* live_game_data_ptr_ = nullptr;

  std::unordered_map<std::string, CachedTile> tile_cache_;
  std::list<std::string> lru_order_;

  ViewMode view_mode_ = ViewMode::kIsland;
  bool dungeon_grid_mode_ = false;
  std::string dungeon_filter_;
  DungeonClusterLayout dungeon_layout_;

  LayerVisibility layers_;
  std::string beat_filter_id_;
  std::unordered_set<int> beat_highlight_maps_;
  std::unordered_set<std::string> beat_highlight_rooms_;
  bool pending_work_only_ = false;
  std::unordered_set<int> pending_maps_;
  std::unordered_set<std::string> pending_rooms_;
  std::string search_query_;

  float zoom_ = 0.16f;
  ImVec2 pan_{16.0f, 16.0f};
  ImVec2 last_canvas_size_{800.0f, 520.0f};
  bool fit_pending_ = true;

  SelectionKind selection_kind_ = SelectionKind::kNone;
  std::string selected_id_;
  int selected_marker_index_ = -1;
  int selected_map_id_ = -1;

  // Drop pin composer state
  bool show_hover_details_ = false;
  bool drop_pin_mode_ = false;
  bool show_pin_composer_ = false;
  bool open_pin_popup_ = false;
  AtlasPin draft_pin_;
  std::string status_message_;
  bool status_is_error_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_WORLD_ATLAS_PANEL_H
