#ifndef YAZE_ZELDA3_DUNGEON_MINECART_JUNCTION_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_JUNCTION_H_

#include <cstdint>

#include "zelda3/dungeon/minecart_object_semantics.h"

namespace yaze::zelda3 {

// Sprites/Objects/minecart.asm CheckForPlayerInput.defaultDirection.
// Entering the closed stem forces a turn even if that arm is unfinished.
// Never redirect the cart to a better connected neighbor.
inline uint8_t MinecartJunctionDefault(uint8_t tile, uint8_t incoming) {
  if ((tile == 0xBB && incoming == kMinecartDirNorth) ||
      (tile == 0xBC && incoming == kMinecartDirSouth))
    return kMinecartDirEast;
  if ((tile == 0xBD && incoming == kMinecartDirEast) ||
      (tile == 0xBE && incoming == kMinecartDirWest))
    return kMinecartDirNorth;
  return incoming;
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_MINECART_JUNCTION_H_
