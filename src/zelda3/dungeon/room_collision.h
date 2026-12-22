#ifndef YAZE_ZELDA3_DUNGEON_ROOM_COLLISION_H
#define YAZE_ZELDA3_DUNGEON_ROOM_COLLISION_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/zelda3_labels.h"

namespace yaze {

class Rom;

namespace zelda3 {

// Vanilla underworld collision ("tile attribute") maps.
//
// After a room is drawn, Underworld_LoadAttributeTable (usdasm bank_01
// #_01B8BF) builds one attribute byte per tilemap tile:
//   COLMAPA $7F2000 (64x64) from TILEMAPA $7E2000 (BG1, the upper layer)
//   COLMAPB $7F3000 (64x64) from TILEMAPB $7E4000 (BG2, the lower layer)
// in four passes:
//   1. Underworld_LoadBasicAttribute_full: TILEATTR[tile number], plus the
//      tile's flip bits for attributes 0x10-0x1B.
//   2. Underworld_LoadObjectAttribute: stars, stairs, layer stairs, water
//      stairs, pots/blocks/pegs, torches, chests and big key locks, from lists
//      the object draw routines recorded while the room was drawn.
//   3. Underworld_LoadDoorAttribute: doorways, locked doors, layer and
//      dungeon toggle doors, the door switch, from the door slot tables.
//   4. Underworld_FlipCrystalPegAttribute when $7EC172 != 0.
// yaze reproduces the recorded lists by replaying the list bookkeeping of
// each RoomDraw_* routine over the room's own objects, doors, pushable blocks
// and torches, in the game's draw order.

inline constexpr size_t kTileAttributeTableSize = 0x200;  // $7EFE00
inline constexpr size_t kCollisionMapTiles = 64 * 64;
// COLMAPA then COLMAPB, indexed like the game: tile = y * 64 + x, plus
// 0x1000 for the lower (BG2) map.
inline constexpr size_t kRoomCollisionBytes = 2 * kCollisionMapTiles;

// Which pass last wrote a collision byte.
enum class CollisionSource : uint8_t {
  kTilemap = 0,      // basic pass (tile attribute table)
  kStar,             // star tiles
  kStairs,           // in-room, spiral and straight stairs
  kLayerStairs,      // auto multi-layer / merged stairs
  kWater,            // water hop stairs, water overlay stairs, water ladders
  kManipulable,      // pots, pegs, blocks, big gray rocks
  kTorch,            // lightable torches
  kChest,            // chests and big chests
  kBigKeyLock,       // big key locks
  kDoor,             // doorway properties
  kLockedDoor,       // closed doors (F0 | slot)
  kDoorLayerToggle,  // layer / dungeon toggle doors (OR 0x10 / 0x20)
  kDoorSwitch,       // the door switcher object
  kCrystalPeg,       // crystal peg swap
  kCustomCollision,  // Oracle's upper-layer overrides at $01:B95B
};

const char* CollisionSourceName(CollisionSource source);

struct RoomCollisionMaps {
  std::array<uint8_t, kRoomCollisionBytes> attributes{};
  std::array<CollisionSource, kRoomCollisionBytes> sources{};

  uint8_t upper(int x, int y) const { return attributes[y * 64 + x]; }
  uint8_t lower(int x, int y) const {
    return attributes[kCollisionMapTiles + y * 64 + x];
  }
};

// Save-file and runtime state that changes the maps. The default is a room
// entered for the first time on a new file: no room flags, pegs not swapped.
struct UnderworldRoomLoadState {
  // The room's save word ($7EF000 + room * 2). Underworld_LoadHeader derives
  // $0400 (= word & 0xF000), $068C (= $0400 | 0x0F00) and
  // $0402 (= (word & 0x0FF0) << 4) from it.
  uint16_t room_save_flags = 0;
  // $068C, the open-door mask, when it differs from the one LoadHeader
  // derives (a room whose shutters opened after it loaded).
  std::optional<uint16_t> door_open_mask;
  // $0468: shutter doors stay closed while it is nonzero. LoadHeader sets 1.
  uint16_t shutter_controller = 1;
  // $7EC172 != 0: Underworld_FlipCrystalPegAttribute swaps 0x66 and 0x67.
  bool crystal_pegs_swapped = false;
};

// Where Underworld_LoadCustomTileTypes (#_0E942A) reads the per-blockset
// types for TILEATTR 0x140-0x1BF (VRAM chars of sheet slots 5-6).
enum class CustomTileTypeSource : uint8_t {
  kVanilla,           // the routine at $0E:942A (or vanilla addresses)
  kHook,              // $0E:942A is a JSL to a copy of the routine with its
                      // own tables (Oracle of Secrets: 24 groups in bank $2C)
  kUnrecognizedHook,  // $0E:942A is a JSL yaze cannot decode; vanilla tables
};

const char* CustomTileTypeSourceName(CustomTileTypeSource source);

struct CustomTileTypeTable {
  CustomTileTypeSource source = CustomTileTypeSource::kVanilla;
  int offsets_pc = 0x071000;  // CustomTileTypesOffset, one word per blockset
  int data_pc = 0x07102A;     // CustomUnderworldTileTypes; offsets add to it
  uint32_t hook_target = 0;   // SNES address of the JSL target, if any
};

// Decodes the routine at $0E:942A, following a JSL there, and returns the two
// table operands it reads. Falls back to the vanilla addresses when the code
// does not match the routine's shape.
CustomTileTypeTable ResolveCustomTileTypeTable(const Rom& rom);

// Tile type names for `rom`: custom-hook names when $0E:942A is a
// decodable JSL hook (CustomTileTypeSource::kHook), vanilla names otherwise.
TileTypeNameSet DetectTileTypeNameSet(const Rom& rom);

// TILEATTR ($7EFE00, 512 bytes): LoadDefaultTileTypes (#_0E97D9) copies
// UnderworldTileTypes ($0E:9659) entries 0x000-0x13F to 0x000 and
// 0x140-0x17F to 0x1C0; Underworld_LoadCustomTileTypes (#_0E942A) copies 0x80
// bytes from CustomUnderworldTileTypes ($0E:902A) +
// CustomTileTypesOffset[blockset] ($0E:9000) to 0x140, or from the tables of
// a hooked copy (ResolveCustomTileTypeTable). `blockset` is room header byte 2
// (Room::blockset()); vanilla has 21 entries, expanded custom tables use 24.
std::array<uint8_t, kTileAttributeTableSize> LoadUnderworldTileAttributeTable(
    const Rom& rom, uint8_t blockset);
std::array<uint8_t, kTileAttributeTableSize> LoadUnderworldTileAttributeTable(
    const Rom& rom, uint8_t blockset, const CustomTileTypeTable& custom);

// Some ROMs hook the room-load code that decides TILEATTR with logic yaze
// cannot decode as tables. Oracle of Secrets' WallSel_HeaderGfx ($01:B641)
// moves $0AA2 to a per-room wall-kit row, and WallSel_LoadTileAttr ($0E:942A)
// loads the kit's base group, then patches chars per kit and per room sync
// style. A replayer runs that code (an emulator lives outside zelda3, so the
// app and z3ed register one) and returns the table the game builds at
// $7EFE00, or nullopt to keep the static table.
struct UnderworldTileTypeReplayRequest {
  int room_id = 0;
  uint8_t blockset = 0;  // room header byte 2 (Room::blockset())
  // The static table (LoadUnderworldTileAttributeTable), which the replay
  // starts from as LoadDefaultTileTypes left it.
  std::array<uint8_t, kTileAttributeTableSize> defaults{};
};
using UnderworldTileTypeReplayer =
    std::function<std::optional<std::array<uint8_t, kTileAttributeTableSize>>(
        const Rom& rom, const UnderworldTileTypeReplayRequest& request)>;

// Registers (or, with nullptr, clears) the process-wide replayer.
void SetUnderworldTileTypeReplayer(UnderworldTileTypeReplayer replayer);

// True when `rom` hooks the header blockset load ($01:B641) or has a
// $0E:942A hook ResolveCustomTileTypeTable cannot decode, so only a replay
// gives the room's real TILEATTR.
bool UnderworldTileTypesNeedReplay(const Rom& rom);

// TILEATTR for one room: the replayer's table when the ROM needs a replay and
// a replayer is registered and succeeds, else LoadUnderworldTileAttributeTable.
// `replayed` (optional) reports which one was used.
std::array<uint8_t, kTileAttributeTableSize> LoadRoomTileAttributeTable(
    const Rom& rom, int room_id, uint8_t blockset, bool* replayed = nullptr);

// Pass 1 only: the attribute of each tile word in `tilemaps`.
RoomCollisionMaps ComputeBasicCollisionMaps(
    const std::array<uint8_t, kTileAttributeTableSize>& table,
    const RoomTilemaps& tilemaps);

// Everything the passes read from a room.
struct RoomCollisionInput {
  int room_id = 0;
  uint8_t blockset = 0;
  uint8_t tag1 = 0;  // $AE
  uint8_t tag2 = 0;  // $AF
  // Room objects as Room holds them: stream objects (list = GetLayerValue())
  // plus pushable blocks and torches (ObjectOption::Block / ::Torch).
  std::vector<RoomObject> objects;
  std::vector<Room::Door> doors;  // stream order
  RoomTilemaps tilemaps;          // BG1 / BG2 words after drawing
};

// All four passes. Tables (tile types, door positions, doorway properties)
// are read from `rom`.
RoomCollisionMaps ComputeRoomCollisionMaps(
    const Rom& rom, const RoomCollisionInput& input,
    const UnderworldRoomLoadState& state = {});

// Project previews can supply the same merged character table the room-load
// hook would install. Apply it before objects, doors and crystal switches.
RoomCollisionMaps ComputeRoomCollisionMapsWithTable(
    const Rom& rom, const RoomCollisionInput& input,
    const std::array<uint8_t, kTileAttributeTableSize>& table,
    const UnderworldRoomLoadState& state = {});

// Model the static Oracle collision stream before object and door writes.
// Excludes event handlers (water gates, hot floors, etc.).
RoomCollisionMaps ComputeOracleRoomCollisionMaps(
    const Rom& rom, const RoomCollisionInput& input,
    const std::array<uint8_t, kTileAttributeTableSize>& table,
    const CustomCollisionMap& custom,
    const UnderworldRoomLoadState& state = {});

bool IsHeaderStairObject(int id);

// The custom map has no layer coordinate. Treat an override anywhere on the
// selected stair, including an explicit floor zero, as ambiguous on both planes.
bool StaircaseTouchesCustomCollision(const RoomObject& object,
                                     const CustomCollisionMap& custom);

enum class StaircaseSlotStatus {
  kResolved,
  kTriggerUnavailable,
  kOverlappingStairs,
  kOutsideRoom,
  kTooManyStairs,
};

struct StaircaseSlotResolution {
  size_t object_index = 0;
  StaircaseSlotStatus status = StaircaseSlotStatus::kTriggerUnavailable;
  std::optional<int> slot;
};

// Resolves room-stream stairs from the shared vanilla collision replay, not
// vector order. Results are a model preview, not custom-engine/runtime proof.
// Ambiguous triggers and more than four stairs never produce editable slots.
std::vector<StaircaseSlotResolution> ResolveVanillaStaircaseSlots(
    const Rom& rom, const RoomCollisionInput& input,
    const UnderworldRoomLoadState& state = {});

// One $0500 (type) / $0540 (position) entry the room's draw routines
// recorded: pots, hammer pegs, big gray rock and bombable floor segments,
// pushable blocks. The object pass gives its tiles attribute 0x70 + slot.
// Values are the replayed WRAM words, so lists past 16 entries show the
// game's own overlap with $0520/$0540.
struct ManipulableSlot {
  int slot = 0;
  size_t object_index = 0;  // into RoomCollisionInput::objects
  uint16_t type = 0;        // $0500
  uint16_t position = 0;    // $0540: tilemap byte index, bit 13 = lower layer
};

// The vanilla replay's manipulable list in slot order. Lifting or hammering a
// tile reads the slot from its attribute; a pot (type & 0xF0F0 == 0x1010) or
// big gray rock (0x2020, first segment's word) then calls RevealPotItem
// (#_01E6B2), which matches a pot-item word whose low 15 bits equal $0540.
std::vector<ManipulableSlot> ResolveVanillaManipulables(
    const Rom& rom, const RoomCollisionInput& input,
    const UnderworldRoomLoadState& state = {});

// Oracle EstateDoor_RestoreTerrain: a kit (DFR1) door stamp changes a door's
// art, not the room. Where the stamp is still BG1's last writer (a grand exit
// always), the cell's collision comes from the word under the stamp, so this
// puts that word back into `tilemaps->bg1`. MakeRoomCollisionInput applies it
// with Room::door_frame_terrain_cells().
void ApplyDoorFrameTerrain(const std::vector<Room::DoorFrameTerrainCell>& cells,
                           RoomTilemaps* tilemaps);

// Convenience for a loaded, rendered room: its objects, doors and header, and
// the tilemaps yaze composed (ComposeYazeRoomTilemaps) unless `tilemaps` is
// given.
RoomCollisionInput MakeRoomCollisionInput(const Room& room);
RoomCollisionInput MakeRoomCollisionInput(const Room& room,
                                          const RoomTilemaps& tilemaps);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_ROOM_COLLISION_H
