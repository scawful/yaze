#ifndef YAZE_APP_EMU_RENDER_UNDERWORLD_TILE_TYPE_REPLAY_H_
#define YAZE_APP_EMU_RENDER_UNDERWORLD_TILE_TYPE_REPLAY_H_

#include <array>
#include <cstdint>
#include <optional>

#include "zelda3/dungeon/room_collision.h"

namespace yaze {

class Rom;

namespace emu {

// Runs the ROM's own room-load code for TILEATTR ($7EFE00) on the 65816 core:
//   1. the JSL at $01:B641 (header blockset load), with [$0D],Y+1 = the
//      header blockset and $A0 = the room, which may move $0AA2;
//   2. Underworld_LoadCustomTileTypes ($0E:942A) and whatever it calls.
// WRAM starts zeroed (a new file in the light world) with $7EFE00 holding
// `request.defaults`. Returns nullopt when the code does not return within
// the opcode budget or executes BRK/COP/STP/WAI.
std::optional<std::array<uint8_t, zelda3::kTileAttributeTableSize>>
ReplayUnderworldTileTypes(
    const Rom& rom, const zelda3::UnderworldTileTypeReplayRequest& request);

// Registers ReplayUnderworldTileTypes with zelda3 (SetUnderworldTileTypeReplayer).
void RegisterUnderworldTileTypeReplayer();

}  // namespace emu
}  // namespace yaze

#endif  // YAZE_APP_EMU_RENDER_UNDERWORLD_TILE_TYPE_REPLAY_H_
