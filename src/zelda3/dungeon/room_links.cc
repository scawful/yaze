#include "zelda3/dungeon/room_links.h"

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_header_destination.h"
#include "zelda3/dungeon/room_layout.h"

namespace yaze::zelda3 {

namespace {

// Sprite 0xD6: Ganon_Phase3_DropTiles ($1D:9055) spawns overlords 0x0C-0x0F.
constexpr uint8_t kGanonSprite = 0xD6;
constexpr int kDirectionWest = 2;
constexpr int kDirectionEast = 3;

bool IsEncodedStreamObject(const RoomObject& object) {
  return (object.options() & ObjectOption::Torch) == ObjectOption::Nothing &&
         (object.options() & ObjectOption::Block) == ObjectOption::Nothing;
}

bool IsKeyStairDoor(DoorType type) {
  return type == DoorType::SmallKeyStairsUp ||
         type == DoorType::SmallKeyStairsDown ||
         type == DoorType::SmallKeyStairsUpLower ||
         type == DoorType::SmallKeyStairsDownLower;
}

int OppositeDirection(int direction) {
  return direction ^ 1;
}

const char* DirectionName(int direction) {
  switch (direction) {
    case 0:
      return "north";
    case 1:
      return "south";
    case 2:
      return "west";
    case 3:
      return "east";
  }
  return "?";
}

std::string RoomHex(int room_id) {
  return absl::StrFormat("0x%02X", room_id);
}

// Hole-making overlords (usdasm bank_09 Overlord_ExecuteSingle table).
const char* HoleOverlordName(int id) {
  switch (id) {
    case 0x0A:
      return "falling square (overlord 0x0A)";
    case 0x0B:
      return "falling bridge (overlord 0x0B)";
    case 0x0C:
    case 0x0D:
    case 0x0E:
    case 0x0F:
      return "falling tiles (overlord 0x0C-0x0F)";
  }
  return nullptr;
}

// The hole tag that makes the holewarp live, or -1. Tags the project
// redefines as warp tags do not make holes.
int LiveHoleTag(const RoomLinkFacts& facts,
                const std::set<uint8_t>& warp_tag_ids) {
  if (!facts.has_hole_tag) {
    return -1;
  }
  for (uint8_t tag : {facts.tag1, facts.tag2}) {
    if (IsHoleRoomTag(tag) && !warp_tag_ids.contains(tag)) {
      return tag;
    }
  }
  // Facts built by hand (tests) may set has_hole_tag without the tag bytes.
  return (IsHoleRoomTag(facts.tag1) || IsHoleRoomTag(facts.tag2)) ? -1 : 0;
}

// Large brazier: its bowl tiles (0x115/0x125) have the pit attribute inside a
// solid rim, so Link falls in only by landing there from the room above
// (vanilla 0x31 -> 0x77 -> Hera fairy room 0xA7).
constexpr int kLargeBrazierObject = 0x11C;

struct DrawnTiles {
  bool pit = false;
  bool pit_outside_braziers = false;
  bool warp = false;
};

// Draws the layout and room objects without graphics, the way
// ComputeObjectTileOwners does, and looks up each drawn tile in the
// blockset's TILEATTR ($7EFE00). Later draws replace earlier ones, as in the
// game's tilemaps. Undrawn tiles are ignored.
absl::StatusOr<DrawnTiles> ScanDrawnTiles(
    Rom* rom, const Room& room, const std::vector<RoomObject>& layout_objects,
    const CustomObjectRenderSnapshot* custom_objects,
    util::StopToken stop_token) {
  DrawnTiles result;
  std::vector<int> bg1(kRoomTilemapWords, -1);
  std::vector<int> bg2(kRoomTilemapWords, -1);
  std::vector<int> bg1_owner(kRoomTilemapWords, -1);
  std::vector<int> bg2_owner(kRoomTilemapWords, -1);
  ObjectDrawer drawer(rom, room.id(), nullptr, custom_objects);
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);
  gfx::BackgroundBuffer buffer1(512, 512);
  gfx::BackgroundBuffer buffer2(512, 512);
  gfx::PaletteGroup palette_group;
  auto draw = [&](RoomObject object,
                  RoomObject::LayerType layer) -> absl::Status {
    if (stop_token.stop_requested()) {
      return absl::CancelledError("Room link scan cancelled");
    }
    object.SetRom(rom);
    object.layer_ = layer;
    trace.clear();
    RETURN_IF_ERROR(drawer.DrawObject(object, buffer1, buffer2, palette_group));
    if (stop_token.stop_requested()) {
      return absl::CancelledError("Room link scan cancelled");
    }
    for (const auto& tile : trace) {
      if (stop_token.stop_requested()) {
        return absl::CancelledError("Room link scan cancelled");
      }
      if (tile.x_tile < 0 || tile.y_tile < 0 ||
          tile.x_tile >= kRoomTilemapSize || tile.y_tile >= kRoomTilemapSize) {
        continue;
      }
      const size_t position =
          static_cast<size_t>(tile.y_tile) * kRoomTilemapSize + tile.x_tile;
      const bool lower = tile.layer == RoomObject::BG2;
      (lower ? bg2 : bg1)[position] = tile.tile_id & 0x3FF;
      (lower ? bg2_owner : bg1_owner)[position] = object.id_;
    }
    return absl::OkStatus();
  };
  // The layout draws first, into the upper tilemap (RoomLayout::Draw).
  for (const auto& object : layout_objects) {
    RETURN_IF_ERROR(draw(object, RoomObject::LayerType::BG1));
  }
  const auto& objects = room.GetTileObjects();
  for (int list = 0; list < 3; ++list) {
    for (const auto& object : objects) {
      if (stop_token.stop_requested()) {
        return absl::CancelledError("Room link scan cancelled");
      }
      if (!IsEncodedStreamObject(object)) {
        continue;
      }
      const int list_index = std::min<int>(object.GetLayerValue(), 2);
      if (list_index != list) {
        continue;
      }
      RETURN_IF_ERROR(draw(object, MapRoomObjectListIndexToDrawLayer(
                                       static_cast<uint8_t>(list))));
    }
  }
  const auto table =
      LoadRoomTileAttributeTable(*rom, room.id(), room.blockset());
  for (int layer = 0; layer < 2; ++layer) {
    const auto& words = layer == 0 ? bg1 : bg2;
    const auto& owners = layer == 0 ? bg1_owner : bg2_owner;
    for (size_t position = 0; position < words.size(); ++position) {
      if (stop_token.stop_requested()) {
        return absl::CancelledError("Room link scan cancelled");
      }
      const int tile = words[position];
      if (tile < 0 || tile >= static_cast<int>(kTileAttributeTableSize)) {
        continue;
      }
      if (IsPitTileAttribute(table[tile])) {
        result.pit = true;
        result.pit_outside_braziers |= owners[position] != kLargeBrazierObject;
      }
      result.warp |= IsWarpTileAttribute(table[tile]);
    }
  }
  return result;
}

// OOSS v1 keeps the public entry points fixed but not the shared resolver.
// The cabin pit return adjusts Link's X after the call and moved the scan.
// Follow only the wrapper selected by this hook. Stale table references in
// other code must not make an unknown route traversable.
bool OossReadsTable(const std::vector<uint8_t>& bytes, uint32_t wrapper,
                    uint32_t table) {
  uint32_t entry = 0;
  if (!internal::TryResolveRoomLayoutLoRomSpan(bytes, wrapper, 14, &entry))
    return false;
  auto match = [&](size_t pc, std::initializer_list<uint8_t> code) {
    return pc <= bytes.size() && code.size() <= bytes.size() - pc &&
           std::equal(code.begin(), code.end(), bytes.begin() + pc);
  };
  if (!match(entry, {0x08, 0xc2, 0x30, 0xda, 0x5a}))
    return false;  // PHP REP PHX PHY
  uint32_t call = entry + 5;
  if (wrapper == 0x6c9e0c) {
    // Spiral: (X & 3) + 1.
    if (!match(call, {0x8a, 0x29, 3, 0, 0x1a}))
      return false;
    call += 5;
  } else {
    // The newer hole loader saves the source room before selecting slot 0.
    if (wrapper == 0x6c9e41 && match(call, {0xa5, 0xa0, 0x48}))
      call += 3;
    const uint8_t slot = wrapper == 0x6c9e1f ? 4 : wrapper == 0x6c9e30 ? 3 : 0;
    if (!match(call, {0xa9, slot, 0}))
      return false;
    call += 3;
  }
  if (bytes[call] != 0x20)
    return false;  // JSR in the wrapper bank
  const uint32_t target =
      (wrapper & 0xff0000) | internal::ReadRoomLayoutLe16(bytes, call + 1);
  uint32_t pc = 0;
  if (!internal::TryResolveRoomLayoutLoRomSpan(bytes, target, 32, &pc))
    return false;
  // TAY, LDX #0, then the source room, slot and target loads in the scan.
  return match(pc, {0xa8, 0xa2, 0, 0}) &&
         internal::ReadRoomLayoutLe32(bytes, pc + 4) == ((table << 8) | 0xbf) &&
         match(pc + 8, {0xc9, 0xff, 0xff, 0xf0}) &&
         match(pc + 13, {0xc5, 0xa0, 0xd0}) &&
         match(pc + 17, {0xe2, 0x20, 0x98}) &&
         internal::ReadRoomLayoutLe32(bytes, pc + 20) ==
             (((table + 2) << 8) | 0xdf) &&
         match(pc + 24, {0xc2, 0x20, 0xd0}) &&
         internal::ReadRoomLayoutLe32(bytes, pc + 28) ==
             (((table + 3) << 8) | 0xbf);
}

// Both compiled transition handlers use the actual Bank $22 header word
// before entering an expanded room. The split starts at $140.
std::optional<bool> RoomIsStaged(std::span<const uint8_t> data, int room) {
  if (room < 0 || room >= kMaxDungeonRoomCount)
    return std::nullopt;
  if (room < kLegacyDungeonRoomCount)
    return true;
  const uint32_t slot =
      room >= kOosrV2RoomBase
          ? kOosrV2HeaderPointersSnes + (room - kOosrV2RoomBase) * 2
          : 0x228000 + room * 2;
  uint32_t pc = 0;
  if (!internal::TryResolveRoomLayoutLoRomSpan(data, slot, 2, &pc))
    return std::nullopt;
  return internal::ReadRoomLayoutLe16(data, pc) >= 0x8000;
}

// The four scroll sites pass E/W/S/N as 0/1/2/3. Follow this wall's
// installed JSL, since the table moves when the room loader changes.
std::optional<DungeonTransitionResolution> ReadCardinalDoor(const Rom& rom,
                                                            int room,
                                                            int direction,
                                                            int along) {
  constexpr std::array<size_t, 4> hooks = {0x1367E, 0x1371F, 0x137C8, 0x13869};
  const int side = 3 - direction;
  const size_t hook = hooks[side];
  const auto& data = rom.vector();
  if (data.size() < hook + 6 || data[hook] != 0xa9 || data[hook + 1] != side ||
      data[hook + 2] != 0x22)
    return std::nullopt;

  DungeonTransitionResolution result;
  result.vanilla_destination =
      DungeonNeighborRoom(room, direction, ResolveRoomCount(&rom));
  const uint32_t handler = internal::ReadRoomLayoutLe32(data, hook + 2) >> 8;
  uint32_t pc = 0;
  if (!internal::TryResolveRoomLayoutLoRomSpan(data, handler, 96, &pc))
    return result;
  // PHK / PLB selects the routine's own bank. Check all three indexed
  // loads (room, direction with quadrant, destination) and the row stride.
  if (internal::ReadRoomLayoutLe32(data, pc) != 0xab4b8b08)
    return result;
  uint32_t table = 0;
  for (size_t i = pc + 4; i + 45 <= pc + 96; ++i) {
    if (data[i] != 0xbd ||
        internal::ReadRoomLayoutLe32(data, i + 3) != 0xf0ffffc9)
      continue;
    const uint32_t base = internal::ReadRoomLayoutLe16(data, i + 1);
    if (data[i + 12] == 0xbd &&
        internal::ReadRoomLayoutLe16(data, i + 13) == base + 2 &&
        internal::ReadRoomLayoutLe32(data, i + 29) == 0xaa000769 &&
        data[i + 42] == 0xbd &&
        internal::ReadRoomLayoutLe16(data, i + 43) == base + 3) {
      table = (handler & 0xff0000) | base;
      break;
    }
  }
  if (!table)
    return result;

  const int key = side | (along >= 32 ? 4 : 0);
  int destination = -1;
  for (size_t i = 0; i <= 128; ++i) {
    uint32_t row = 0;
    if (!internal::TryResolveRoomLayoutLoRomSpan(data, table, i * 7 + 2, &row))
      return result;
    row += i * 7;
    const int from = internal::ReadRoomLayoutLe16(data, row);
    if (from == 0xffff) {
      if (destination < 0)
        return std::nullopt;
      const auto staged = RoomIsStaged(data, destination);
      if (!staged.has_value())
        return result;
      result.override_destination = destination;
      result.destination = *staged ? destination : result.vanilla_destination;
      result.method = *staged ? DungeonTransitionMethod::kOosrCardinal
                              : DungeonTransitionMethod::kOosrCardinalUnstaged;
      return result;
    }
    if (row + 7 > data.size())
      return result;
    const int flags = data[row + 2];
    const bool matches = (flags & 0x80) ? (flags & 3) == side : flags == key;
    if (from == room && matches && destination < 0)
      destination = internal::ReadRoomLayoutLe16(data, row + 3);
  }
  return result;  // No terminator in the supported range.
}

}  // namespace

const char* RoomReferenceKindName(RoomReferenceKind kind) {
  switch (kind) {
    case RoomReferenceKind::kEntrance:
      return "entrance";
    case RoomReferenceKind::kHole:
      return "hole";
    case RoomReferenceKind::kSpawn:
      return "spawn";
    case RoomReferenceKind::kUnplacedEntrance:
      return "unplaced_entrance";
    case RoomReferenceKind::kDoor:
      return "door";
    case RoomReferenceKind::kStair:
      return "stair";
    case RoomReferenceKind::kHolewarp:
      return "holewarp";
    case RoomReferenceKind::kWarpTag:
      return "warp_tag";
    case RoomReferenceKind::kHeaderOnly:
      return "header_only";
    case RoomReferenceKind::kProjectListing:
      return "project";
    case RoomReferenceKind::kDungeonMap:
      return "dungeon_map";
    case RoomReferenceKind::kTeleportDoor:
      return "teleport_door";
  }
  return "?";
}

const char* RoomDoorRoleName(RoomDoorRole role) {
  switch (role) {
    case RoomDoorRole::kNeighbor:
      return "neighbor";
    case RoomDoorRole::kTeleport:
      return "teleport";
    case RoomDoorRole::kExit:
      return "exit";
    case RoomDoorRole::kKeyStairs:
      return "key_stairs";
  }
  return "?";
}

bool IsDungeonRoomId(int room_id) {
  return IsDungeonRoomId(room_id, kDungeonRoomCount);
}

bool IsDungeonRoomId(int room_id, int room_count) {
  return room_id >= 0 && room_id < room_count;
}

bool IsDungeonRoomId(const Rom& rom, int room_id) {
  if (!rom.is_loaded()) {
    return IsDungeonRoomId(room_id);
  }
  return IsDungeonRoomId(room_id, ResolveRoomCount(rom.vector()));
}

int DungeonNeighborRoom(int room_id, int direction, int room_count) {
  if (!IsDungeonRoomId(room_id, room_count)) {
    return -1;
  }
  const int low = room_id & 0xFF;
  const int row = low >> 4;
  const int col = low & 0x0F;
  int target = -1;
  switch (direction) {
    case 0:  // North
      target = row > 0 ? room_id - 16 : -1;
      break;
    case 1:  // South
      target = row < 15 ? room_id + 16 : -1;
      break;
    case 2:  // West
      target = col > 0 ? room_id - 1 : -1;
      break;
    case 3:  // East
      target = col < 15 ? room_id + 1 : -1;
      break;
  }
  return IsDungeonRoomId(target, room_count) ? target : -1;
}

int CheckedHeaderDestinationRoom(int source_room_id, uint8_t header_byte,
                                 int room_count) {
  const int room = ResolveHeaderDestinationRoom(source_room_id, header_byte);
  return IsDungeonRoomId(room, room_count) ? room : -1;
}

const char* DungeonTransitionMethodName(DungeonTransitionMethod method) {
  switch (method) {
    case DungeonTransitionMethod::kVanillaHeader:
      return "vanilla_header";
    case DungeonTransitionMethod::kOossOverride:
      return "ooss_override";
    case DungeonTransitionMethod::kOossFallback:
      return "ooss_fallback";
    case DungeonTransitionMethod::kOossUnstagedFallback:
      return "ooss_unstaged_fallback";
    case DungeonTransitionMethod::kOosrCardinal:
      return "oosr_cardinal";
    case DungeonTransitionMethod::kOosrCardinalUnstaged:
      return "oosr_cardinal_unstaged_fallback";
    case DungeonTransitionMethod::kUnsupported:
      return "unsupported_dispatch";
  }
  return "unsupported_dispatch";
}

// Outer-wall door slots (USDASM RoomDraw_DoorPartner*): N/W 0..5, S/E 6..11.
bool IsOuterDoorPosition(int direction, int position) {
  if (position < 0 || position >= 12 || direction < 0 || direction > 3) {
    return false;
  }
  return (direction == 0 || direction == 2) ? position < 6 : position >= 6;
}

std::optional<DungeonTransitionResolution> ResolveCardinalDoor(
    const Room& room, int direction, uint8_t position) {
  const auto* rom = room.rom();
  if (!rom || !rom->is_loaded() || direction < 0 || direction > 3 ||
      !IsOuterDoorPosition(direction, position))
    return std::nullopt;
  const auto [x, y] = DoorPositionManager::PositionToTileCoords(
      position, static_cast<DoorDirection>(direction));
  return ReadCardinalDoor(*rom, room.id(), direction, direction < 2 ? x : y);
}

DungeonTransitionResolution ResolveDungeonTransition(
    const Rom& rom, int source_room, int engine_slot, uint8_t header_byte,
    DungeonTransitionTrigger trigger) {
  DungeonTransitionResolution result;
  if (engine_slot < 0 || engine_slot > 4 || source_room < 0 ||
      source_room >= kMaxDungeonRoomCount || !rom.is_loaded()) {
    return result;
  }
  result.vanilla_destination =
      ResolveHeaderDestinationRoom(source_room, header_byte);
  const auto& bytes = rom.vector();
  // Check the load site for this particular transition. A partially patched
  // ROM can use the vanilla pit loader and the OOSS staircase dispatcher.
  struct Hook {
    size_t pc;
    uint32_t target;
    uint32_t vanilla_load;
  };
  Hook hook;
  switch (trigger) {
    case DungeonTransitionTrigger::kStair:
      if (engine_slot == 0)
        return result;
      hook = {0xC3D0, 0x6C9E0C, 0x7EC001BF};
      break;
    case DungeonTransitionTrigger::kEastDoor:
      if (engine_slot != 4)
        return result;
      hook = {0x13670, 0x6C9E1F, 0x7EC004AF};
      break;
    case DungeonTransitionTrigger::kWestDoor:
      if (engine_slot != 3)
        return result;
      hook = {0x13711, 0x6C9E30, 0x7EC003AF};
      break;
    case DungeonTransitionTrigger::kPit:
      if (engine_slot != 0)
        return result;
      hook = {0x394BA, 0x6C9E41, 0x7EC000AF};
      break;
    case DungeonTransitionTrigger::kWarpTile:
      if (engine_slot != 0)
        return result;
      hook = {0x3D146, 0x6C9E41, 0x7EC000AF};
      break;
    default:
      return result;
  }
  constexpr size_t header = 0x361E00;  // $6C:9E00
  constexpr std::array<uint8_t, 4> magic = {'O', 'O', 'S', 'S'};
  const bool has_header =
      bytes.size() >= header + magic.size() &&
      std::equal(magic.begin(), magic.end(), bytes.begin() + header);
  if (bytes.size() < hook.pc + 6)
    return result;
  const uint32_t instruction = internal::ReadRoomLayoutLe32(bytes, hook.pc);
  if (instruction == hook.vanilla_load &&
      internal::ReadRoomLayoutLe16(bytes, hook.pc + 4) == 0xa085) {
    result.method = DungeonTransitionMethod::kVanillaHeader;
    result.destination = result.vanilla_destination;
    return result;
  }
  if (instruction != ((hook.target << 8) | 0x22) ||
      internal::ReadRoomLayoutLe16(bytes, hook.pc + 4) != 0xeaea ||
      !has_header || bytes.size() < header + 12 ||
      internal::ReadRoomLayoutLe16(bytes, header + 4) != 1) {
    return result;
  }
  const int capacity = bytes[header + 6];
  const uint32_t table = internal::ReadRoomLayoutLe32(bytes, header + 8);
  uint32_t pc = 0;
  if (capacity == 0 || !internal::TryResolveRoomLayoutLoRomSpan(
                           bytes, table, capacity * 5 + 2, &pc)) {
    return result;
  }
  if (!OossReadsTable(bytes, hook.target, table))
    return result;
  int match = -1;
  bool terminated = false;
  for (int i = 0; i <= capacity; ++i) {
    const size_t row = pc + i * 5;
    const int source = internal::ReadRoomLayoutLe16(bytes, row);
    if (source == 0xffff) {
      terminated = true;
      break;
    }
    if (i == capacity || bytes[row + 2] > 4) {
      return result;
    }
    const int target = internal::ReadRoomLayoutLe16(bytes, row + 3);
    // The engine skips an out-of-range target and keeps scanning.
    if (source == source_room && bytes[row + 2] == engine_slot &&
        target < kMaxDungeonRoomCount && match < 0) {
      match = target;
    }
  }
  if (!terminated)
    return result;
  result.override_destination = match;
  result.method = DungeonTransitionMethod::kOossFallback;
  result.destination = source_room >= kLegacyDungeonRoomCount
                           ? header_byte
                           : result.vanilla_destination;
  if (match < 0)
    return result;
  const auto staged = RoomIsStaged(bytes, match);
  if (!staged.has_value()) {
    result.destination = -1;
    result.method = DungeonTransitionMethod::kUnsupported;
    return result;
  }
  if (!*staged) {
    result.method = DungeonTransitionMethod::kOossUnstagedFallback;
    return result;
  }
  result.method = DungeonTransitionMethod::kOossOverride;
  result.destination = match;
  return result;
}

bool UsesExpandedEntranceTables(const Rom& rom) {
  const auto layout =
      ResolveEntranceLayout(rom.vector(), EntranceLayoutAccess::kInspect);
  return layout.ok() && layout->kind == EntranceLayoutKind::kZscreamExpanded;
}

std::optional<DungeonEntranceTarget> ReadDungeonEntranceTarget(
    const Rom& rom, int entrance_id) {
  const auto& data = rom.vector();
  const auto layout =
      ResolveEntranceLayout(data, EntranceLayoutAccess::kInspect);
  if (!layout.ok() || entrance_id < 0 ||
      entrance_id >= ActiveRegularEntranceCount(*layout)) {
    return std::nullopt;
  }
  const int room_pc = layout->address(EntranceField::kRoom, entrance_id);
  const int dungeon_pc = layout->address(EntranceField::kDungeon, entrance_id);
  if (room_pc + 1 >= static_cast<int>(data.size()) ||
      dungeon_pc >= static_cast<int>(data.size())) {
    return std::nullopt;
  }
  DungeonEntranceTarget target;
  target.room_id = data[room_pc] | (data[room_pc + 1] << 8);
  target.dungeon_id = data[dungeon_pc];
  target.expanded = layout->kind == EntranceLayoutKind::kZscreamExpanded;
  return target;
}

// Pits, pit edges, layer-2 pit masks, and bombable floor (bombing it opens a
// hole that uses the holewarp, e.g. Oracle D5 0xAD -> boss room 0xAC).
bool IsPitObjectId(int id) {
  return (id >= 0x023 && id <= 0x02E) || id == 0x06A || id == 0x06B ||
         id == 0x0A4 || id == 0x0C2 || id == 0x0C3 || id == 0xFC7 ||
         id == 0xFE6;
}

// 0xFCA warp tile, 0xFCF warp tile drawn disabled. Vanilla puts 0xFCF in the
// rooms above the fairy rooms that Module07_07_0F_FallingFadeIn ($02:8EBB)
// special-cases: 0xA9 -> 0x89 (Eastern) and 0xBE -> 0x4F (Ice Palace).
bool IsWarpTileObjectId(int id) {
  return id == 0xFCA || id == 0xFCF;
}

bool IsHoleRoomTag(uint8_t tag) {
  switch (static_cast<TagKey>(tag)) {
    case TagKey::Holes_0:
    case TagKey::Open_Chest_Activate_Holes_0:
    case TagKey::Holes_1:
    case TagKey::Holes_2:
    case TagKey::Holes_3:
    case TagKey::Holes_4:
    case TagKey::Holes_5:
    case TagKey::Holes_6:
    case TagKey::Holes_7:
    case TagKey::Holes_8:
    case TagKey::Open_Chest_for_Holes_8:
      return true;
    default:
      return false;
  }
}

// TileBehavior_Pit: 0x20 and 0xB0-0xBD (pits under Somaria tracks).
bool IsPitTileAttribute(uint8_t attribute) {
  return attribute == 0x20 || (attribute >= 0xB0 && attribute <= 0xBD);
}

bool IsWarpTileAttribute(uint8_t attribute) {
  return attribute == 0x4B;
}

RoomLinkFacts CollectLoadedRoomLinkFacts(const Room& room,
                                         const PitDamageTable* pit_table) {
  RoomLinkFacts facts;
  facts.room_id = room.id();
  facts.blockset = room.blockset();
  facts.tag1 = static_cast<uint8_t>(room.tag1());
  facts.tag2 = static_cast<uint8_t>(room.tag2());
  facts.holewarp_byte = room.holewarp();
  for (int slot = 0; slot < 4; ++slot) {
    facts.stair_bytes[slot] = room.staircase_room(slot);
  }
  if (const auto* rom = room.rom(); rom != nullptr && rom->is_loaded()) {
    auto& t = facts.transitions.emplace();
    for (int slot = 0; slot < 4; ++slot) {
      t.stairs[slot] = ResolveDungeonTransition(*rom, room.id(), slot + 1,
                                                facts.stair_bytes[slot]);
    }
    t.pit = ResolveDungeonTransition(*rom, room.id(), 0, facts.holewarp_byte,
                                     DungeonTransitionTrigger::kPit);
    t.warp_tile =
        ResolveDungeonTransition(*rom, room.id(), 0, facts.holewarp_byte,
                                 DungeonTransitionTrigger::kWarpTile);
    t.east_door =
        ResolveDungeonTransition(*rom, room.id(), 4, facts.stair_bytes[3],
                                 DungeonTransitionTrigger::kEastDoor);
    t.west_door =
        ResolveDungeonTransition(*rom, room.id(), 3, facts.stair_bytes[2],
                                 DungeonTransitionTrigger::kWestDoor);
  }
  facts.in_pit_damage_table =
      pit_table != nullptr &&
      pit_table->Contains(static_cast<uint16_t>(room.id()));
  facts.has_hole_tag = IsHoleRoomTag(facts.tag1) || IsHoleRoomTag(facts.tag2);

  for (const auto& object : room.GetTileObjects()) {
    if (!IsEncodedStreamObject(object)) {
      continue;
    }
    facts.has_pits |= IsPitObjectId(object.id_);
    facts.has_warp_tiles |= IsWarpTileObjectId(object.id_);
  }
  if (room.has_custom_collision()) {
    for (uint8_t tile : room.custom_collision().tiles) {
      facts.has_pits |= IsPitTileAttribute(tile);
      facts.has_warp_tiles |= IsWarpTileAttribute(tile);
    }
  }
  for (const auto& sprite : room.GetSprites()) {
    if (sprite.IsOverlord()) {
      if (const char* name = HoleOverlordName(sprite.id())) {
        facts.hole_sprite = name;
        break;
      }
    } else if (sprite.id() == kGanonSprite) {
      facts.hole_sprite = "Ganon's falling floor (sprite 0xD6)";
      break;
    }
  }

  int source_index = 0;
  for (const auto& door : room.GetDoors()) {
    RoomLinkFacts::Door fact;
    fact.source_index = source_index++;
    fact.direction = static_cast<int>(door.direction);
    const auto [tile_x, tile_y] = door.GetTileCoords();
    fact.tile_x = tile_x;
    fact.tile_y = tile_y;
    fact.along = (fact.direction <= 1) ? tile_x : tile_y;
    fact.outer = IsOuterDoorPosition(fact.direction, door.position);
    fact.type = static_cast<uint8_t>(door.type);
    // Preserve both records and their indices for the inspector. Neither
    // face of this exit is a link to the next room on the grid.
    if (IsExitDoorType(door.type) || IsPairedExitSlot(door, room.GetDoors())) {
      fact.role = RoomDoorRole::kExit;
    } else if (!IsRoomConnectionDoorType(door.type)) {
      continue;  // Layer and dungeon swap markers.
    } else if (IsKeyStairDoor(door.type)) {
      fact.role = RoomDoorRole::kKeyStairs;
    } else if (fact.type == kTeleportDoorType &&
               (fact.direction == kDirectionWest ||
                fact.direction == kDirectionEast)) {
      fact.role = RoomDoorRole::kTeleport;
    }
    if (fact.role == RoomDoorRole::kNeighbor)
      fact.cardinal = ResolveCardinalDoor(room, fact.direction, door.position);
    facts.doors.push_back(fact);
  }
  return facts;
}

absl::StatusOr<RoomLinkFacts> CollectRoomLinkFacts(
    Rom* rom, const Room& room, const PitDamageTable* pit_table,
    const CustomObjectRenderSnapshot* custom_objects,
    util::StopToken stop_token) {
  if (stop_token.stop_requested()) {
    return absl::CancelledError("Room link scan cancelled");
  }
  RoomLinkFacts facts = CollectLoadedRoomLinkFacts(room, pit_table);

  RoomLayout layout(rom);
  RETURN_IF_ERROR(layout.LoadLayout(room.layout_id(), stop_token));
  const auto& layout_objects = layout.GetObjects();

  bool has_stairs = false;
  for (const auto& object : layout_objects) {
    facts.has_pits |= IsPitObjectId(object.id_);
    facts.has_warp_tiles |= IsWarpTileObjectId(object.id_);
  }
  for (const auto& object : room.GetTileObjects()) {
    has_stairs |=
        IsEncodedStreamObject(object) && IsHeaderStairObject(object.id_);
  }
  if (rom != nullptr && rom->is_loaded()) {
    ASSIGN_OR_RETURN(
        const DrawnTiles drawn,
        ScanDrawnTiles(rom, room, layout_objects, custom_objects, stop_token));
    if (drawn.pit && !facts.has_pits) {
      facts.pits_only_in_braziers = !drawn.pit_outside_braziers;
    }
    facts.has_pits |= drawn.pit;
    facts.has_warp_tiles |= drawn.warp;
  }

  // Stair objects -> header slots, same replay as
  // `dungeon-describe-room --include-staircase-resolution`.
  if (has_stairs && rom != nullptr) {
    auto collision_input = MakeRoomCollisionInput(room);
    collision_input.objects.insert(collision_input.objects.begin(),
                                   layout_objects.begin(),
                                   layout_objects.end());
    const size_t prefix_size = layout_objects.size();
    const auto resolutions =
        ResolveVanillaStaircaseSlots(*rom, collision_input);
    int placement_index = 0;
    for (const auto& resolution : resolutions) {
      if (resolution.object_index < prefix_size) {
        continue;
      }
      if (StaircaseTouchesCustomCollision(
              collision_input.objects[resolution.object_index],
              room.custom_collision())) {
        // A real override on this stair cannot be resolved by placement order.
        ++placement_index;
        continue;
      }
      if (resolution.slot.has_value() && *resolution.slot >= 0 &&
          *resolution.slot < 4) {
        facts.stair_slot_used[*resolution.slot] = true;
        facts.stair_slot_estimated[*resolution.slot] = false;
      } else if (placement_index < 4 &&
                 !facts.stair_slot_used[placement_index]) {
        // Replay could not place it; fall back to placement order.
        facts.stair_slot_used[placement_index] = true;
        facts.stair_slot_estimated[placement_index] = true;
      }
      ++placement_index;
    }
  }

  if (stop_token.stop_requested()) {
    return absl::CancelledError("Room link scan cancelled");
  }
  return facts;
}

std::vector<RoomLink> CollectRoomLinks(int room_id,
                                       const RoomLinkFactsLookup& lookup,
                                       const std::set<uint8_t>& warp_tag_ids,
                                       int room_count) {
  std::vector<RoomLink> links;
  if (!IsDungeonRoomId(room_id, room_count) || !lookup) {
    return links;
  }
  const RoomLinkFacts* self = lookup(room_id);
  if (self == nullptr) {
    return links;
  }
  const RoomLinkFacts& f = *self;
  auto facts_of = [&](int room) -> const RoomLinkFacts* {
    return IsDungeonRoomId(room, room_count) ? lookup(room) : nullptr;
  };
  auto make = [&](RoomReferenceKind kind, int raw_to) {
    RoomLink link;
    link.from = room_id;
    link.raw_to = raw_to;
    link.to = IsDungeonRoomId(raw_to, room_count) ? raw_to : -1;
    link.kind = kind;
    return link;
  };
  auto same_blockset = [&](int room) {
    const RoomLinkFacts* other = facts_of(room);
    return other != nullptr && other->blockset == f.blockset;
  };
  auto effective = [&](RoomLink& link,
                       const DungeonTransitionResolution& transition) {
    link.transition = transition;
    link.raw_to = link.transition->destination;
    link.to = IsDungeonRoomId(link.raw_to, room_count) ? link.raw_to : -1;
    if (link.raw_to < 0) {
      link.strong = false;
      link.detail += " (unsupported transition dispatcher)";
    }
  };
  // Header slots that stair objects in `room` use.
  auto stair_targets = [&](int room) {
    std::vector<int> targets;
    const RoomLinkFacts* other = facts_of(room);
    if (other == nullptr) {
      return targets;
    }
    for (int slot = 0; slot < 4; ++slot) {
      if (other->stair_slot_used[slot]) {
        targets.push_back(
            other->transitions
                ? other->transitions->stairs[slot].destination
                : ResolveHeaderDestinationRoom(room, other->stair_bytes[slot]));
      }
    }
    return targets;
  };

  // ---- Doors ---------------------------------------------------------------
  std::array<bool, 4> teleport_slot{};
  for (size_t index = 0; index < f.doors.size(); ++index) {
    const auto& door = f.doors[index];
    if (!door.outer || (door.role != RoomDoorRole::kNeighbor &&
                        door.role != RoomDoorRole::kTeleport)) {
      continue;
    }
    if (door.role == RoomDoorRole::kTeleport) {
      const int slot = door.direction == kDirectionEast ? 3 : 2;
      RoomLink link =
          make(RoomReferenceKind::kTeleportDoor,
               ResolveHeaderDestinationRoom(room_id, f.stair_bytes[slot]));
      link.slot = slot;
      link.direction = door.direction;
      link.door = static_cast<int>(index);
      link.strong = true;
      link.detail = absl::StrFormat(
          "teleport door from %s (%s wall, stair "
          "slot %d)",
          RoomHex(room_id), DirectionName(door.direction), slot + 1);
      if (f.transitions)
        effective(link, door.direction == kDirectionEast
                            ? f.transitions->east_door
                            : f.transitions->west_door);
      link.owner_ok = same_blockset(link.to);
      teleport_slot[slot] = true;
      links.push_back(std::move(link));
      continue;
    }
    const int neighbor =
        door.cardinal
            ? door.cardinal->destination
            : DungeonNeighborRoom(room_id, door.direction, room_count);
    if (neighbor < 0) {
      continue;
    }
    bool mutual = false;
    if (const RoomLinkFacts* other = facts_of(neighbor)) {
      for (const auto& back : other->doors) {
        if (back.outer &&
            (back.role == RoomDoorRole::kNeighbor ||
             back.role == RoomDoorRole::kTeleport) &&
            back.direction == OppositeDirection(door.direction) &&
            (!back.cardinal || back.cardinal->destination == room_id) &&
            std::abs(back.along - door.along) <= 3) {
          mutual = true;
          break;
        }
      }
    }
    RoomLink link = make(RoomReferenceKind::kDoor, neighbor);
    link.direction = door.direction;
    link.door = static_cast<int>(index);
    link.strong = mutual;
    link.owner_ok = mutual;
    link.transition = door.cardinal;
    link.detail =
        mutual
            ? absl::StrFormat("door from %s (%s wall)", RoomHex(room_id),
                              DirectionName(door.direction))
            : absl::StrFormat("one-sided door from %s (%s wall, no door back)",
                              RoomHex(room_id), DirectionName(door.direction));
    links.push_back(std::move(link));
  }

  // ---- Header stair slots -------------------------------------------------
  const bool warp_tag =
      warp_tag_ids.contains(f.tag1) || warp_tag_ids.contains(f.tag2);
  for (int slot = 0; slot < 4; ++slot) {
    RoomLink link =
        make(RoomReferenceKind::kStair,
             ResolveHeaderDestinationRoom(room_id, f.stair_bytes[slot]));
    link.slot = slot;
    if (f.stair_slot_used[slot]) {
      link.strong = true;
      link.detail = absl::StrFormat(
          "stair (slot %d) in %s%s", slot + 1, RoomHex(room_id),
          f.stair_slot_estimated[slot] ? ", slot by placement order" : "");
      if (f.transitions)
        effective(link, f.transitions->stairs[slot]);
      if (f.stair_slot_estimated[slot] && link.transition &&
          link.transition->method != DungeonTransitionMethod::kVanillaHeader) {
        link.strong = false;
      }
      const auto back = stair_targets(link.to);
      link.owner_ok =
          same_blockset(link.to) ||
          std::find(back.begin(), back.end(), room_id) != back.end();
    } else if (warp_tag) {
      link.kind = RoomReferenceKind::kWarpTag;
      link.strong = true;
      link.owner_ok = same_blockset(link.to);
      link.detail = absl::StrFormat("warp tag quadrant %d in %s", slot + 1,
                                    RoomHex(room_id));
    } else if (teleport_slot[slot]) {
      continue;  // The teleport door link already covers this slot.
    } else if (f.stair_bytes[slot] != 0) {
      link.kind = RoomReferenceKind::kHeaderOnly;
      link.detail = absl::StrFormat(
          "header stair slot %d of %s (no stair object uses it)", slot + 1,
          RoomHex(room_id));
    } else {
      continue;  // Byte 0 with no user: not a reference.
    }
    links.push_back(std::move(link));
  }

  // ---- Holewarp -----------------------------------------------------------
  if (warp_tag) {
    // The project tag replaces the live holewarp with its quadrant stair
    // slot, regardless of which floor source triggers the warp. Preserve an
    // unused nonzero header byte for inspection without traversing it.
    if (f.holewarp_byte != 0) {
      RoomLink header =
          make(RoomReferenceKind::kHeaderOnly,
               ResolveHeaderDestinationRoom(room_id, f.holewarp_byte));
      header.detail = absl::StrFormat(
          "header holewarp of %s (overridden by warp tag quadrant slots)",
          RoomHex(room_id));
      links.push_back(std::move(header));
    }
    return links;
  }
  RoomLink hole = make(RoomReferenceKind::kHolewarp,
                       ResolveHeaderDestinationRoom(room_id, f.holewarp_byte));
  const int hole_tag = LiveHoleTag(f, warp_tag_ids);
  std::string hole_source;
  if (f.has_pits) {
    hole.holewarp_cause = RoomHolewarpCause::kPits;
    hole_source = f.pits_only_in_braziers
                      ? "large-brazier pits (entered by falling from the "
                        "room above)"
                      : "pits";
  } else if (hole_tag > 0) {
    hole.holewarp_cause = RoomHolewarpCause::kTag;
    hole_source = absl::StrFormat("tag-driven holes (tag 0x%02X)", hole_tag);
  } else if (hole_tag == 0) {
    hole.holewarp_cause = RoomHolewarpCause::kTag;
    hole_source = "tag-driven holes";
  } else if (!f.hole_sprite.empty()) {
    hole.holewarp_cause = RoomHolewarpCause::kSprite;
    hole_source = f.hole_sprite;
  }
  if (f.has_warp_tiles) {
    // An independently installed warp hook can diverge from the pit loader.
    // Preserve both traversals when this room actually offers both triggers.
    if (!hole_source.empty() && !f.in_pit_damage_table && f.transitions &&
        f.transitions->pit.destination !=
            f.transitions->warp_tile.destination) {
      RoomLink pit = hole;
      pit.strong = true;
      pit.detail = absl::StrFormat("%s in %s", hole_source, RoomHex(room_id));
      effective(pit, f.transitions->pit);
      pit.owner_ok = same_blockset(pit.to);
      links.push_back(std::move(pit));
    }
    hole.holewarp_cause = RoomHolewarpCause::kWarpTiles;
    hole.strong = true;
    hole.detail = absl::StrFormat("warp tiles in %s", RoomHex(room_id));
  } else if (!hole_source.empty() && !f.in_pit_damage_table) {
    hole.strong = true;
    hole.detail = absl::StrFormat("%s in %s", hole_source, RoomHex(room_id));
  } else if (!hole_source.empty()) {
    hole.detail = absl::StrFormat(
        "holewarp of %s (its %s only cost a heart: RoomsWithPitDamage)",
        RoomHex(room_id), hole_source);
  } else if (f.holewarp_byte != 0) {
    hole.kind = RoomReferenceKind::kHeaderOnly;
    hole.detail = absl::StrFormat(
        "header holewarp of %s (no pits, holes or warp tiles there)",
        RoomHex(room_id));
  } else {
    return links;  // Byte 0 with no user: not a reference.
  }
  if (hole.strong && f.transitions)
    effective(hole,
              f.has_warp_tiles ? f.transitions->warp_tile : f.transitions->pit);
  hole.owner_ok = same_blockset(hole.to);
  if (hole.strong && !hole.owner_ok) {
    hole.detail += " (other blockset)";
  }
  links.push_back(std::move(hole));
  return links;
}

RoomLinkFactsCache::RoomLinkFactsCache(Rom* rom)
    : rom_(rom),
      facts_(rom != nullptr && rom->is_loaded()
                 ? ResolveRoomCount(rom->vector())
                 : kDungeonRoomCount) {
  if (rom_ != nullptr && rom_->is_loaded()) {
    auto table = std::make_unique<PitDamageTable>();
    if (PitDamageTable::LoadFromRom(rom_, table.get()).ok()) {
      pit_table_ = std::move(table);
    }
  }
}

RoomLinkFactsCache::~RoomLinkFactsCache() = default;

const RoomLinkFacts* RoomLinkFactsCache::Get(int room_id) {
  if (!status_.ok() || !IsDungeonRoomId(room_id, room_count()) ||
      rom_ == nullptr || !rom_->is_loaded()) {
    return nullptr;
  }
  auto& slot = facts_[room_id];
  if (!slot.has_value()) {
    Room room = LoadRoomFromRom(rom_, room_id);
    room.LoadSprites();
    status_ = UseRoom(room);
    if (!status_.ok())
      return nullptr;
  }
  return &*slot;
}

absl::Status RoomLinkFactsCache::UseRoom(const Room& room) {
  if (!IsDungeonRoomId(room.id(), room_count()) || !rom_ ||
      room.rom() != rom_ || !rom_->is_loaded())
    return absl::InvalidArgumentError("Room does not belong to this graph");
  auto collected = CollectRoomLinkFacts(rom_, room, pit_table_.get());
  if (!collected.ok())
    return collected.status();
  facts_[room.id()] = std::move(*collected);
  return absl::OkStatus();
}

RoomLinkFactsLookup RoomLinkFactsCache::AsLookup() {
  return [this](int room_id) {
    return Get(room_id);
  };
}

absl::Status ValidateSpawnEntranceId(const Rom& rom, int spawn_id,
                                     uint16_t entrance_id) {
  ASSIGN_OR_RETURN(const auto layout, ResolveEntranceLayout(rom.vector()));
  const int active_count = ActiveRegularEntranceCount(layout);
  if (entrance_id >= active_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon spawn point 0x%02X entrance ID 0x%04X is outside [0, "
        "0x%02X)",
        spawn_id, entrance_id, active_count));
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
