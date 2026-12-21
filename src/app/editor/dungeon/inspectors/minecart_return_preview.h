#pragma once

#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

// Preserve the displayed ride's heading on a straight. Neighbor counts alone
// cannot distinguish the path back to the old dock from the way forward.
inline std::vector<zelda3::MinecartDockCandidate> PreviewReturnCells(
    const MinecartRideInspectorState& state, const zelda3::Room& room) {
  auto cells = zelda3::FindCandidateReturnDockCells(
      room, state.move_dock_route_id, state.move_dock_source_x,
      state.move_dock_source_y);
  if (!state.move_return_dock_mode || state.move_dock_stop_tile ||
      state.move_dock_room != room.id() || !state.active_trace ||
      state.active_trace->steps.empty())
    return cells;
  const auto& steps = state.active_trace->steps;
  const auto& first = steps.front();
  if (first.room_id != room.id() || first.floor != 0 ||
      first.tile_x != state.move_dock_source_x ||
      first.tile_y != state.move_dock_source_y)
    return cells;  // A separately previewed return leg starts elsewhere.

  std::array<uint8_t, 64 * 64> headings{};
  for (const auto& step : steps) {
    if (step.room_id != room.id() || step.floor != 0 || step.tile_x < 0 ||
        step.tile_x >= 64 || step.tile_y < 0 || step.tile_y >= 64 ||
        (step.rail_tile != 0xB0 && step.rail_tile != 0xB1) ||
        !(zelda3::MinecartCollisionTileDirMask(step.rail_tile) & step.dir))
      continue;
    headings[step.tile_y * 64 + step.tile_x] |= step.dir;
  }
  for (auto& cell : cells) {
    if (cell.current_dock)
      continue;
    // Keep normal rail inference for unvisited or multiply traversed cells.
    switch (headings[cell.tile_y * 64 + cell.tile_x]) {
      case zelda3::kMinecartDirNorth:
        cell.inferred_stop_tile = 0xB8;
        break;
      case zelda3::kMinecartDirSouth:
        cell.inferred_stop_tile = 0xB7;
        break;
      case zelda3::kMinecartDirEast:
        cell.inferred_stop_tile = 0xB9;
        break;
      case zelda3::kMinecartDirWest:
        cell.inferred_stop_tile = 0xBA;
        break;
    }
  }
  return cells;
}

}  // namespace yaze::editor
