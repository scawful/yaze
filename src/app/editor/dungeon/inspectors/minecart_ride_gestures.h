#pragma once

#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"

namespace yaze::editor {

// The inspector owns different gestures from the Tracks panel. That panel
// cancels its tools every idle frame, even while the inspector is drawing.
inline void CancelRoomRailGestures(MinecartRideInspectorState& ride) {
  ride.move_return_dock_mode = false;
  ride.move_dock_stop_tile = 0;
  ride.draw_rail_mode = false;
  ride.stroke_dragging = false;
  ride.stroke_points.clear();
  ride.open_crossing_popup = false;
  ride.pending_crossing_plan.reset();
  ride.status_message.clear();
  ride.status_is_error = false;
  // A lever can deliberately target a switch in a different room.
}

inline void CancelRideTool(MinecartRideInspectorState& ride) {
  CancelRoomRailGestures(ride);
  ride.link_lever_mode = false;
}

}  // namespace yaze::editor
