#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RIDE_INSPECTOR_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RIDE_INSPECTOR_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/minecart_route_model.h"

namespace yaze::gui {
struct CanvasRuntime;
}  // namespace yaze::gui

namespace yaze::zelda3 {
class Room;
}  // namespace yaze::zelda3

namespace yaze::editor {

class DungeonCanvasViewer;

struct MinecartRideInspectorState {
  int network_room_id = -1;
  uint64_t network_signature = 0;
  std::vector<zelda3::MinecartTrackStart> starts;
  std::optional<zelda3::MinecartNetworkModel> network;

  // Interactive canvas sub-modes inside normal Select mode.
  bool move_return_dock_mode = false;
  int move_dock_route_id = 0;
  int move_dock_source_x = -1;
  int move_dock_source_y = -1;
  uint8_t move_dock_stop_tile = 0xB9;

  bool link_lever_mode = false;
  size_t link_source_sprite_index = 0;
  int link_source_room_id = -1;

  bool draw_rail_mode = false;
  zelda3::RailStrokeStyle stroke_style = zelda3::RailStrokeStyle::kFloor;
  bool stroke_cap_endpoints = false;
  bool stroke_dragging = false;
  std::vector<std::pair<int, int>> stroke_points;
  std::optional<zelda3::RailStrokePlan> pending_crossing_plan;
  bool open_crossing_popup = false;

  // Live simulation & preview controls.
  bool preview_reverse = false;
  uint32_t preview_switch_mask = 0;
  std::map<std::pair<int, size_t>, zelda3::RubbleSimState>
      preview_rubble_states;
  std::optional<zelda3::MinecartRideTraceResult> active_trace;
  bool has_switch_branches = false;
  std::pair<zelda3::MinecartRideTraceResult, zelda3::MinecartRideTraceResult>
      active_switch_branches;
  uint64_t auto_selection_token = 0;

  // Pending edit values.
  int attach_route_id = 0;
  int attach_x = 0;
  int attach_y = 0;
  uint8_t attach_stop_tile = 0xB9;

  std::string status_message;
  bool status_is_error = false;
};

// Rebuilds/refreshes the cached network model across loaded rooms on demand.
const zelda3::MinecartNetworkModel* EnsureMinecartRideNetworkModel(
    DungeonCanvasViewer& viewer);

// True when the active single selection in `viewer` is a minecart dock ($A3),
// lever ($AF), switch track ($B0), rail visual object (0x31/0x32 T/0x57..0x5A),
// or loose rubble roadblock (0x6E subtype 2).
bool HasMinecartRideInspectorSelection(DungeonCanvasViewer& viewer);

// Renders the contextual right-shelf inspector for the active minecart
// selection (or room minecart tools when a canvas gesture is active).
void DrawMinecartRideInspector(DungeonCanvasViewer& viewer);

// Draws route trace, switch branch previews, partner dock markers, two-wheel
// roadblock highlights, issue indicators, and stroke/dock snap previews.
void DrawMinecartRideCanvasOverlay(DungeonCanvasViewer& viewer,
                                   const gui::CanvasRuntime& rt,
                                   zelda3::Room& room, int room_id);

// Handles canvas pointer input for `Move return dock`, `Link to lever`, and
// `Draw rail` centerline strokes. Returns true when input was consumed.
bool HandleMinecartRideCanvasInput(DungeonCanvasViewer& viewer,
                                   const gui::CanvasRuntime& rt,
                                   zelda3::Room& room, int room_id);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_RIDE_INSPECTOR_H_
