#pragma once

#include "zelda3/dungeon/minecart_object_semantics.h"

namespace yaze::editor {

// D6HotFloor_Rects_99 covers only bare upper-floor cells. A stop can
// conceal either a rail or bare floor until its override is removed.
inline bool InGoronBerthHeatZone(bool oracle, int room, int x, int y) {
  return oracle && room == 0x99 && x >= 42 && x < 54 && y >= 46 && y < 54;
}

// Oracle Minecart_SetStartFromStopTile and Goron_StrikeOreWagon.
// Keep the special boarding and reload advice local to the Goron berth.
inline bool IsOreWagonBerth(bool oracle, int room, int route) {
  return oracle && room == 0x99 && route == 19;
}

inline uint8_t BerthDeparture(bool wagon, uint8_t stop_direction) {
  return wagon ? zelda3::kMinecartDirWest : stop_direction;
}

enum class WagonWedge { kAbsent, kSameFloor, kOtherFloor, kMultiple };

template <typename Sprites>
WagonWedge FindWagonWedge(const Sprites& actors, int floor) {
  WagonWedge result = WagonWedge::kAbsent;
  for (const auto& actor : actors) {
    if (actor.deleted() || actor.id() != 0xB7 || actor.subtype() != 4)
      continue;
    if (result != WagonWedge::kAbsent)
      return WagonWedge::kMultiple;
    result = actor.layer() == floor ? WagonWedge::kSameFloor
                                    : WagonWedge::kOtherFloor;
  }
  return result;
}

}  // namespace yaze::editor
