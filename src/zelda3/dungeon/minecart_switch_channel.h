#ifndef YAZE_ZELDA3_DUNGEON_MINECART_SWITCH_CHANNEL_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_SWITCH_CHANNEL_H_

#include "zelda3/dungeon/minecart_route_model.h"

namespace yaze::zelda3 {

// Oracle d6_form_switches.asm uses the low three bits. The Brakeman
// control in mineswitch.asm uses a crew flag instead of SwitchRam.
inline bool IsMinecartFormLever(int subtype) {
  return subtype >= 8 && subtype < 24 && (subtype & 7) != 7;
}

inline int MinecartSwitchChannel(int id, int subtype) {
  if (subtype < 0 || subtype >= 32 || (subtype & 7) == 7)
    return -1;
  if (id == kMinecartSwitchTrackSpriteId)
    return subtype;
  if (id != kMinecartLeverSpriteId || subtype == 0x1E)
    return -1;
  return IsMinecartFormLever(subtype) ? subtype & 7 : subtype;
}

// D6FormSwitch_Long runs before D9Actor_MainHandled. Ordinary $AF actors
// in these two rooms show the saved Bombchu result, independent of channel.
inline bool IsMinecartBombchuTarget(int room, int id, int subtype) {
  return (room == 0xD7 || room == 0xD9) && id == kMinecartLeverSpriteId &&
         subtype >= 0 && subtype < 32 && (subtype & 7) != 7 &&
         !IsMinecartFormLever(subtype);
}

inline int MinecartRoomSwitchChannel(int room, int id, int subtype) {
  return IsMinecartBombchuTarget(room, id, subtype)
             ? -1
             : MinecartSwitchChannel(id, subtype);
}

}  // namespace yaze::zelda3
#endif  // YAZE_ZELDA3_DUNGEON_MINECART_SWITCH_CHANNEL_H_
