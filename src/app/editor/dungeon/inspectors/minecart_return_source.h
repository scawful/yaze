#pragma once

#include <algorithm>
#include <optional>
#include <span>

#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/dungeon/minecart_track_source.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

inline bool HasUniqueRideHome(const zelda3::MinecartNetworkModel& model,
                              const zelda3::MinecartTrackStart& start) {
  const auto* home = model.FindRoom(start.room_id);
  return home &&
         std::count_if(home->docks.begin(), home->docks.end(),
                       [&](const auto& dock) {
                         return dock.route_id == start.id &&
                                dock.role == zelda3::MinecartDockRole::kHome;
                       }) == 1;
}

// Consult the network that supplied Move, before replacing it with a fresh
// preview. Ignore independent track rows that did not arm this gesture.
inline bool ReturnDockSourceMatches(const MinecartRideInspectorState& state,
                                    const zelda3::Room& room,
                                    std::optional<size_t> selected,
                                    std::span<const MinecartTrack> tracks) {
  if (!state.move_return_dock_mode || !state.network ||
      state.move_dock_room != room.id() || !selected ||
      *selected >= room.GetSprites().size())
    return false;
  const auto* before = state.network->FindRoom(room.id());
  if (!before || !(before->custom_collision == room.custom_collision()))
    return false;
  const auto& actor = room.GetSprites()[*selected];
  const int route = state.move_dock_route_id;
  if (actor.deleted() || actor.id() != zelda3::kMinecartSpriteId ||
      actor.layer() != 0 || actor.subtype() != route ||
      actor.x() * 2 != state.move_dock_source_x ||
      actor.y() * 2 != state.move_dock_source_y)
    return false;
  bool found = false;
  for (const auto& dock : before->docks) {
    if (dock.tile_x != state.move_dock_source_x ||
        dock.tile_y != state.move_dock_source_y || dock.layer != 0)
      continue;
    if (found || dock.sprite_index != *selected || dock.route_id != route ||
        dock.role != zelda3::MinecartDockRole::kReturn)
      return false;
    found = true;
  }
  if (!found)
    return false;
  const zelda3::MinecartTrackStart* start = nullptr;
  for (const auto& row : state.network->starts) {
    if (row.id != route)
      continue;
    if (start || row.room_id <= 0)
      return false;
    start = &row;
  }
  if (!start || !HasUniqueRideHome(*state.network, *start))
    return false;
  bool matched = false;
  for (const auto& row : tracks) {
    if (row.id != route)
      continue;
    if (matched || row.room_id != start->room_id ||
        row.start_x != start->start_x || row.start_y != start->start_y)
      return false;
    matched = true;
  }
  return matched;
}

}  // namespace yaze::editor
