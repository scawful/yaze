#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_FUN_METRICS_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_FUN_METRICS_PANEL_H_

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/project.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_fun_metrics.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace editor {

/**
 * @class DungeonFunMetricsPanel
 * @brief Live Fun & Difficulty Metrics inspector for the active dungeon room
 *        and its enclosing dungeon rollup.
 *
 * Evaluates directly from in-memory `zelda3::Room` state so adding, removing,
 * or moving sprites/objects or changing room tags updates every metric on the
 * next frame without saving the ROM.
 */
class DungeonFunMetricsPanel : public WindowContent {
 public:
  DungeonFunMetricsPanel() = default;

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "dungeon.fun_metrics"; }
  std::string GetDisplayName() const override { return "Fun & Difficulty"; }
  std::string GetIcon() const override { return ICON_MD_INSIGHTS; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 47; }
  std::string GetWorkflowGroup() const override { return "Editors"; }

  // ==========================================================================
  // WindowContent Drawing
  // ==========================================================================

  void Draw(bool* p_open) override;

  // ==========================================================================
  // Dependencies
  // ==========================================================================

  void SetRom(Rom* rom);
  void SetProject(project::YazeProject* project);
  void SetRooms(DungeonRoomStore* rooms) { rooms_ = rooms; }
  void SetCurrentRoomId(int room_id) { current_room_id_ = room_id; }
  void SetJumpToRoomCallback(std::function<void(int)> callback) {
    on_jump_to_room_ = std::move(callback);
  }

  void ReloadSpriteRegistry();

 private:
  void EnsureRegistryAndTablesLoaded();
  zelda3::FunMetricsOptions BuildOptions() const;
  const zelda3::VanillaDungeonReference& ResolveVanillaReference(
      const core::DungeonEntry* active_dungeon) const;

  void DrawHeaderAndRegistryBadge(const core::DungeonEntry* active_dungeon);
  void DrawWhatIfControls(const core::DungeonEntry* active_dungeon);
  void DrawRoomScorecard(const zelda3::RoomFunMetrics& metrics);
  void DrawRoutePacing(const zelda3::FunMetricsOptions& options);
  void DrawDoorwayHazards(const zelda3::RoomFunMetrics& metrics);
  void DrawTagWarnings(const zelda3::RoomFunMetrics& metrics);
  void DrawPerSpriteTable(const zelda3::RoomFunMetrics& metrics);
  void DrawDungeonRollup(const core::DungeonEntry* active_dungeon,
                         const zelda3::FunMetricsOptions& options);

  const zelda3::Room* GetOrLoadRoomSnapshot(int room_id);

  Rom* rom_ = nullptr;
  project::YazeProject* project_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  int current_room_id_ = -1;
  std::function<void(int)> on_jump_to_room_;

  // Interactive "What-If" controls.
  zelda3::MailTier mail_tier_ = zelda3::MailTier::kGreen;
  int expected_hearts_ = 6;
  int vanilla_ref_index_ = 0;  // 0 = Auto, 1..12 = EP..GT.
  bool vanilla_mode_ = false;

  // Cached ROM property table and auto-discovered sprite registry.
  bool tables_loaded_ = false;
  bool registry_checked_ = false;
  zelda3::SpritePropertyTable property_table_;
  std::optional<zelda3::SpriteMetricsRegistry> sprite_registry_;
  std::string registry_status_error_;

  // Read-only snapshots for dungeon rollup rooms not currently loaded in
  // `rooms_`. Cleared whenever `rom_` changes.
  std::unordered_map<int, zelda3::Room> rom_snapshot_cache_;
  char route_sequence_[1024]{};
  std::string route_error_;
  std::string route_plan_error_;
  std::string route_plan_name_;
  std::filesystem::path entry_profiles_path_;
  std::string entry_profile_error_;
  std::optional<zelda3::DungeonEntryProfile> entry_profile_;
  char entry_stop_[32] = "D6";
  int entry_hp_ = 24;
  int entry_magic_ = 64;
  zelda3::DungeonRouteLegs route_legs_;
  std::optional<zelda3::DungeonRoutePacing> measured_route_;
  std::optional<zelda3::DungeonRoutePacing> baseline_route_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_FUN_METRICS_PANEL_H_
