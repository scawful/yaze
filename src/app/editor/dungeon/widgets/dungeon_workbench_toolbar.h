#ifndef YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_WORKBENCH_TOOLBAR_H
#define YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_WORKBENCH_TOOLBAR_H

#include <cstddef>
#include <deque>
#include <functional>

#include "app/editor/dungeon/dungeon_workbench_state.h"

namespace yaze::editor {

class DungeonCanvasViewer;

struct DungeonWorkbenchToolbarParams {
  DungeonWorkbenchLayoutState* layout = nullptr;

  int* current_room_id = nullptr;
  int* previous_room_id = nullptr;
  bool* split_view_enabled = nullptr;
  int* compare_room_id = nullptr;

  DungeonCanvasViewer* primary_viewer = nullptr;
  DungeonCanvasViewer* compare_viewer = nullptr;

  std::function<void(int)> on_room_selected;
  std::function<const std::deque<int>&()> get_recent_rooms;
  std::function<void(int)> on_open_room_panel;
  std::function<void(int)> forget_recent_room;
  std::function<void(bool)> set_workflow_mode;
  std::function<void(int)> on_save_room;
  std::function<void()> on_request_dungeon_map;
  std::function<void(float)> draw_entrance_context;
  std::function<void(bool in_overflow)> draw_tools;
  std::function<void()> draw_save_content;
  std::function<void()> draw_layout_options;

  char* compare_search_buf = nullptr;
  size_t compare_search_buf_size = 0;
};

// Draws the stitched "Workbench" toolbar (room nav + compare + key view
// toggles). Intended to replace per-canvas header chrome in Workbench mode.
class DungeonWorkbenchToolbar {
 public:
  struct InteractionModeInfo {
    const char* icon = "";
    const char* label = "Select";
    bool is_non_select = false;
  };

  // Describes the viewer's active editing/interaction mode for the workbench
  // mode pill and overflow escape affordance.
  static InteractionModeInfo DescribeInteractionMode(
      const DungeonCanvasViewer* viewer);

  // Keep adjacency navigation available by default; only hide it when the
  // stitched toolbar is genuinely too narrow to fit cleanly.
  static bool ShouldShowInlineRoomNav(float toolbar_width);

  // Returns true when the user requested switching out of Workbench mode.
  // Caller should apply that mode change after finishing current ImGui scopes.
  static bool Draw(const DungeonWorkbenchToolbarParams& params);
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_WORKBENCH_TOOLBAR_H
