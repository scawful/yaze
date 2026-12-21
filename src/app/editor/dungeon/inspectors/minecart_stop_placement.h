#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_STOP_PLACEMENT_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_STOP_PLACEMENT_H_

#include "zelda3/dungeon/minecart_route_model.h"

namespace yaze::editor {

// Oracle D6Yard_RestoreParkedCart checks the exact stored position. The
// adjacent B7 cells are distinct even though they share a 16px grid cell.
inline const char* MinecartYardReturnHint(
    const zelda3::MinecartNetworkModel& network, int route_id,
    const zelda3::MinecartRideTraceResult& trace) {
  if ((route_id != 2 && route_id != 3) ||
      trace.outcome != zelda3::MinecartRideOutcome::kReachedDock ||
      trace.end_room_id != 0x77 || trace.end_floor != 0 ||
      trace.end_tile_y != 19 ||
      (trace.end_tile_x != 50 && trace.end_tile_x != 51))
    return nullptr;
  const auto* room = network.FindRoom(0x77);
  if (!room || room->RailTileAt(trace.end_tile_x, 19, 0) != 0xB7)
    return nullptr;
  if (trace.end_tile_x == 50)
    return "This stop is 8 px west of the yard restore point. Return preview "
           "assumes a cart.";
  for (const auto& dock : room->docks) {
    if (dock.route_id == route_id && dock.layer == 0 && dock.tile_x == 16 &&
        dock.tile_y == 22)
      return "Yard restore coordinates match. Return preview assumes a cart.";
  }
  return "Yard restore point reached. No matching upper-level cart at the "
         "west dock.";
}

// Compare saved sprite origins with the exact 8px stop, including odd cells.
// Special yard and relay code can relocate a cart. No result proves respawn.
inline const char* MinecartStopPlacementText(
    const zelda3::MinecartNetworkModel& network, int route_id,
    const zelda3::MinecartRideTraceResult& trace) {
  const auto* room = network.FindRoom(trace.end_room_id);
  if (!room || route_id < 0)
    return "Cart placement unknown.";

  bool elsewhere = false;
  bool other_floor = false;
  for (const auto& dock : room->docks) {
    if (dock.route_id != route_id)
      continue;
    if (dock.layer != trace.end_floor) {
      other_floor = true;
    } else if (dock.tile_x == trace.end_tile_x &&
               dock.tile_y == trace.end_tile_y) {
      return "Same route placed at this stop.";
    } else {
      elsewhere = true;
    }
  }
  if (elsewhere)
    return "Same route placed elsewhere on this floor.";
  if (other_floor)
    return "Same route placed only on another floor.";
  return "No matching cart placed in this room.";
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_MINECART_STOP_PLACEMENT_H_
