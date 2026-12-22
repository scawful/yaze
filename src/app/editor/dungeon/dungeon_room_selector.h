#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_SELECTOR_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_SELECTOR_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"

#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/workspace/room_ownership_menu.h"
#include "app/editor/editor.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/game_data.h"

namespace yaze {

namespace project {
struct YazeProject;
}  // namespace project

namespace editor {

struct DungeonRoomSelectorTestPeer;

/**
 * @brief Intent for room selection in the dungeon editor.
 */
enum class RoomSelectionIntent {
  kFocusInWorkbench,  // Default: navigate workbench to this room
  kOpenStandalone,    // Open as separate panel (even in workbench mode)
  kPreview,           // Update state only, don't show/focus panels
};

/**
 * @brief Handles room and entrance selection UI
 */
class DungeonRoomSelector {
  friend struct DungeonRoomSelectorTestPeer;

 public:
  explicit DungeonRoomSelector(Rom* rom = nullptr) : rom_(rom) {}

  void Draw();
  void DrawRoomSelector(RoomSelectionIntent single_click_intent =
                            RoomSelectionIntent::kFocusInWorkbench);
  void DrawRoomBrowser(RoomSelectionIntent single_click_intent =
                           RoomSelectionIntent::kFocusInWorkbench);
  void DrawEntranceSelector();
  void DrawEntranceBrowser();

  // Unified context setter (preferred)
  void SetContext(EditorContext ctx) {
    SetRom(ctx.rom);
    game_data_ = ctx.game_data;
  }
  EditorContext context() const { return {rom_, game_data_}; }

  // Individual setters for compatibility
  void SetRom(Rom* rom) {
    if (rom_ != rom) {
      rom_ = rom;
      InvalidateRoomLabelCache();
    }
  }
  Rom* rom() const { return rom_; }
  void SetGameData(zelda3::GameData* game_data) { game_data_ = game_data; }
  zelda3::GameData* game_data() const { return game_data_; }
  void SetProject(const project::YazeProject* project) {
    if (project_ != project) {
      project_ = project;
      InvalidateRoomLabelCache();
    }
  }

  // Room selection
  void set_current_room_id(uint16_t room_id) {
    if (current_room_id_ != room_id) {
      pending_scroll_room_id_ = room_id;
    }
    current_room_id_ = room_id;
  }
  int current_room_id() const { return current_room_id_; }

  void set_active_rooms(const ImVector<int>& rooms) { active_rooms_ = rooms; }
  const ImVector<int>& active_rooms() const { return active_rooms_; }
  ImVector<int>& mutable_active_rooms() { return active_rooms_; }

  // Entrance selection
  void set_current_entrance_id(int entrance_id) {
    current_entrance_id_ = entrance_id;
  }
  int current_entrance_id() const { return current_entrance_id_; }

  // Room data access
  void set_rooms(DungeonRoomStore* rooms) {
    if (rooms_ != rooms) {
      rooms_ = rooms;
      InvalidateRoomLabelCache();
    }
  }
  void set_entrances(std::array<zelda3::RoomEntrance,
                                zelda3::kNumDungeonEntranceSlots>* entrances) {
    entrances_ = entrances;
  }
  void set_spawn_points(
      std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>*
          spawn_points) {
    spawn_points_ = spawn_points;
  }

  // Callback for room selection events (single-click / default)
  void SetRoomSelectedCallback(std::function<void(int)> callback) {
    room_selected_callback_ = std::move(callback);
  }
  [[deprecated("Use SetRoomSelectedCallback() instead")]] void
  set_room_selected_callback(std::function<void(int)> callback) {
    SetRoomSelectedCallback(std::move(callback));
  }

  // Intent-aware room selection callback (double-click, context menu)
  void SetRoomSelectedWithIntentCallback(
      std::function<void(int, RoomSelectionIntent)> callback) {
    room_intent_callback_ = std::move(callback);
  }

  // Callback for entrance selection events (triggers room opening)
  void SetEntranceSelectedCallback(std::function<void(int)> callback) {
    entrance_selected_callback_ = std::move(callback);
  }
  [[deprecated("Use SetEntranceSelectedCallback() instead")]] void
  set_entrance_selected_callback(std::function<void(int)> callback) {
    SetEntranceSelectedCallback(std::move(callback));
  }

  using RoomLabelEditCallback =
      std::function<absl::Status(int, std::optional<std::string>)>;
  using GroupLabelEditCallback = std::function<absl::Status(
      const std::string&, std::optional<std::string>)>;
  using GroupColorEditCallback =
      std::function<absl::Status(const std::string&, std::optional<ImU32>)>;

  void SetHistoryCallback(std::function<void(int)> callback) {
    history_callback_ = std::move(callback);
  }
  void SetRoomLabelEditCallback(RoomLabelEditCallback callback) {
    room_label_edit_callback_ = std::move(callback);
  }
  void SetGroupLabelEditCallback(GroupLabelEditCallback callback) {
    group_label_edit_callback_ = std::move(callback);
  }
  void SetGroupColorEditCallback(GroupColorEditCallback callback) {
    group_color_edit_callback_ = std::move(callback);
  }

  void SetRoomAssignCallback(RoomOwnershipMenu::AssignCallback callback) {
    ownership_menu_.SetCallback(std::move(callback));
  }

  // Get dungeon name from blockset value (public utility)
  static const char* GetBlocksetGroupName(uint8_t blockset);

  // Project resource_labels type key for room-level fallback grouping
  // (decimal room ID -> readable group name).
  static constexpr const char* kRoomGroupLabelType = "room_group";

  // Room label/filter cache & hover controls
  void InvalidateRoomLabelCache() {
    room_label_cache_valid_ = false;
    room_filter_cache_dirty_ = true;
  }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }
  void RequestSearchFocus() { focus_room_filter_ = true; }
  size_t room_label_cache_rebuilds_for_testing() const {
    return room_label_cache_rebuilds_;
  }
  size_t room_filter_cache_rebuilds_for_testing() const {
    return room_filter_cache_rebuilds_;
  }
  const std::vector<std::string>& cached_room_labels_for_testing() const {
    return cached_room_labels_;
  }
  void SetRoomFilterForTesting(const char* text) {
    snprintf(room_filter_.InputBuf, sizeof(room_filter_.InputBuf), "%s",
             text ? text : "");
    room_filter_.Build();
    room_filter_cache_dirty_ = true;
  }
  void SetFlatListViewForTesting(bool flat) {
    view_mode_ = flat ? kViewList : kViewGrouped;
  }
  bool has_pending_room_scroll_for_testing() const {
    return pending_scroll_room_id_ >= 0;
  }

 private:
  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  const project::YazeProject* project_ = nullptr;
  RoomOwnershipMenu ownership_menu_;
  uint16_t current_room_id_ = 0;
  int pending_scroll_room_id_ = -1;
  int current_entrance_id_ = 0;
  ImVector<int> active_rooms_;

  DungeonRoomStore* rooms_ = nullptr;
  std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots>*
      entrances_ = nullptr;
  std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>*
      spawn_points_ = nullptr;

  // Callback for room selection events (single-click / default)
  std::function<void(int)> room_selected_callback_;

  // Intent-aware room selection callback (double-click, context menu)
  std::function<void(int, RoomSelectionIntent)> room_intent_callback_;

  // Callback for entrance selection events
  std::function<void(int)> entrance_selected_callback_;
  std::function<void(int)> history_callback_;
  RoomLabelEditCallback room_label_edit_callback_;
  GroupLabelEditCallback group_label_edit_callback_;
  GroupColorEditCallback group_color_edit_callback_;

  std::unordered_map<std::string, bool> group_open_override_;
  int group_expand_all_request_ = 0;
  std::string pending_group_rename_key_;
  bool open_group_rename_popup_ = false;
  char group_rename_buffer_[128] = {};
  std::string group_rename_error_;
  int pending_room_rename_id_ = -1;
  bool open_room_rename_popup_ = false;
  char room_rename_buffer_[128] = {};
  std::string room_rename_error_;

  void DrawRoomRowContextMenu(int room_id, const std::string& display_name);
  void DrawRenamePopups();

  ImGuiTextFilter room_filter_;
  ImGuiTextFilter entrance_filter_;

  // View mode for room list
  enum ViewMode : uint8_t {
    kViewList = 0,     // Flat list (original)
    kViewGrouped = 1,  // Grouped by dungeon/blockset
  };
  ViewMode view_mode_ = kViewGrouped;

  struct RoomLabelCacheKey {
    const Rom* rom = nullptr;
    uint64_t rom_revision = 0;
    size_t rom_size = 0;
    const project::YazeProject* project = nullptr;
    bool project_opened = false;
    int room_count = 0;
    uint64_t project_labels_hash = 0;

    bool operator==(const RoomLabelCacheKey& other) const = default;
  };

  // Cached formatted room labels and filtered indices for virtualization
  std::vector<std::string> cached_room_labels_;
  bool room_label_cache_valid_ = false;
  RoomLabelCacheKey room_label_cache_key_{};
  size_t room_label_cache_rebuilds_ = 0;

  enum class RoomGroupTier : uint8_t {
    kRegisteredDungeon = 0,
    kProjectRoomGroup = 1,
    kBlockset = 2,
    kUnloaded = 3,
  };

  struct RoomGroupSortKey {
    RoomGroupTier tier = RoomGroupTier::kUnloaded;
    int numeric_order = 255;
    std::string folded_name;
    std::string raw_name;

    bool operator<(const RoomGroupSortKey& other) const;
  };

  struct ResolvedRoomGroup {
    RoomGroupSortKey sort_key;
    std::string state_key;
    std::string storage_key;
    std::string name;
    bool is_dungeon_group = false;
    bool is_room_group = false;
    ImU32 accent_color = 0;
    bool has_custom_color = false;
  };

  std::vector<int> filtered_room_indices_;
  std::vector<int> filtered_entrance_indices_;
  bool room_filter_cache_dirty_ = true;
  std::string last_room_filter_;
  uint64_t last_filter_group_state_hash_ = 0;
  size_t room_filter_cache_rebuilds_ = 0;
  std::string last_entrance_filter_;
  RoomCompositeOutput room_tooltip_composite_;
  bool show_hover_details_ = false;
  bool focus_room_filter_ = false;

  RoomLabelCacheKey ComputeRoomLabelCacheKey() const;
  uint64_t ComputeLoadedRoomBlocksetHash() const;
  std::optional<std::string> FindProjectRoomGroup(int room_id) const;
  ResolvedRoomGroup ResolveRoomGroup(int room_id,
                                     ImU32 fallback_accent_color = 0) const;
  bool EnsureRoomLabelCache();
  const std::string& GetCachedRoomLabel(int room_id) const;
  void RebuildRoomFilterCache();
  void RebuildEntranceFilterCache();
  void DrawRoomHoverTooltip(int room_id, const std::string& display_name);
  void DrawRoomSelectorInternal(RoomSelectionIntent single_click_intent,
                                bool show_room_id_input);
  void DrawEntranceSelectorInternal(bool show_properties);

  // Draw the grouped-by-dungeon view
  void DrawGroupedRoomList(RoomSelectionIntent single_click_intent);
};

}  // namespace editor
}  // namespace yaze

#endif
