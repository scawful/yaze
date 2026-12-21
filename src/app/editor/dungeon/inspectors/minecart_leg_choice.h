#pragma once

#include <cstddef>
#include <cstdint>

#include "zelda3/dungeon/minecart_junction.h"
#include "zelda3/dungeon/minecart_route_model.h"

namespace yaze::editor {

inline bool RideHasExit(const zelda3::MinecartRideStep& step, uint8_t dir) {
  const auto tile = step.rail_tile;
  return (tile == 0xB6 || (tile >= 0xBB && tile <= 0xBE)) &&
         dir != zelda3::OppositeMinecartDir(step.dir) &&
         (zelda3::MinecartCollisionTileDirMask(tile) & dir);
}

// Steps record the incoming heading. If the wheels stopped on the junction
// itself the resolved heading lives on the result instead of the next step.
inline uint8_t RideExit(const zelda3::MinecartRideTraceResult& trace,
                        size_t i) {
  return i + 1 < trace.steps.size() ? trace.steps[i + 1].dir : trace.end_dir;
}

// The inspector allows one manual turn per leg. Carry it across a rubble
// change only, never into a restarted ride, new switch layout or return leg.
inline void KeepRideTurn(const zelda3::MinecartRideTraceResult& trace,
                         zelda3::MinecartRideTraceOptions& opts) {
  for (size_t i = 0; i < trace.steps.size(); ++i) {
    const auto& step = trace.steps[i];
    const auto exit = RideExit(trace, i);
    if (!RideHasExit(step, exit) ||
        exit == zelda3::MinecartJunctionDefault(step.rail_tile, step.dir))
      continue;
    opts.turn_room = step.room_id;
    opts.turn_x = step.tile_x;
    opts.turn_y = step.tile_y;
    opts.turn_dir = exit;
    return;
  }
}

}  // namespace yaze::editor
