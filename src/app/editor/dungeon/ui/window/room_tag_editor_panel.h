#ifndef YAZE_APP_EDITOR_DUNGEON_PANELS_ROOM_TAG_EDITOR_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_PANELS_ROOM_TAG_EDITOR_PANEL_H_

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>

#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/project.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace editor {

/**
 * @class RoomTagEditorPanel
 * @brief WindowContent showing all room tag slots and their usage across rooms
 *
 * Displays a table of tag slots (0x00 through ~0x3A) with columns for:
 * - Slot index (hex)
 * - Vanilla name from resource labels
 * - ASM label from hack manifest (if available)
 * - Feature flag status (enabled/disabled)
 * - Status indicator (Active/Disabled/Available/Vanilla)
 * - Count of rooms using this tag
 *
 * Also provides quick-assign combo boxes for the current room's Tag1 and Tag2.
 *
 * @see WindowContent - Base interface
 * @see HackManifest - ASM tag metadata source
 */
class RoomTagEditorPanel : public WindowContent {
 public:
  RoomTagEditorPanel() = default;

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "dungeon.room_tags"; }
  std::string GetDisplayName() const override { return "Room Tags"; }
  std::string GetIcon() const override { return ICON_MD_LABEL; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 45; }
  std::string GetWorkflowGroup() const override { return "Editors"; }

  // ==========================================================================
  // WindowContent Drawing
  // ==========================================================================

  void Draw(bool* p_open) override;

  // ==========================================================================
  // Dependencies
  // ==========================================================================

  void SetProject(project::YazeProject* project) { project_ = project; }
  void SetRooms(DungeonRoomStore* rooms) {
    rooms_ = rooms;
    cache_dirty_ = true;
  }
  void SetCurrentRoomId(int room_id) {
    if (current_room_id_ != room_id) {
      edit_error_.clear();
    }
    current_room_id_ = room_id;
  }
  void SetMetadataEditCallback(
      std::function<absl::Status(int, const RoomMetadataEdit&)> callback) {
    on_metadata_edit_ = std::move(callback);
  }
  void InvalidateUsageCache() { cache_dirty_ = true; }
  void SetFilterTextForTesting(const char* text) {
    snprintf(filter_text_, sizeof(filter_text_), "%s", text ? text : "");
  }
  const char* filter_text_for_testing() const { return filter_text_; }

 private:
  void DrawTagTable();
  void DrawQuickAssign();
  void RebuildRoomCountCache();

  project::YazeProject* project_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  int current_room_id_ = -1;
  std::function<absl::Status(int, const RoomMetadataEdit&)> on_metadata_edit_;
  std::string edit_error_;

  // Cache: tag_index -> count of rooms using it
  std::unordered_map<int, int> tag_usage_count_;
  bool cache_dirty_ = true;

  // Filter
  char filter_text_[128] = {};
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_PANELS_ROOM_TAG_EDITOR_PANEL_H_
