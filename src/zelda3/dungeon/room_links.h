#ifndef YAZE_ZELDA3_DUNGEON_ROOM_LINKS_H_
#define YAZE_ZELDA3_DUNGEON_ROOM_LINKS_H_

// Room links: the ways the game moves Link from one underworld room to
// another. The room census (room_census.h) and the z3ed graph commands
// (dungeon-graph, dungeon-discover, dungeon-room-graph) build their edges
// here, so they agree on:
// - Entrances: the game reads ZScream's bank $0F tables when $02:D99F is
//   hooked (ReadDungeonEntranceTarget).
// - Header destinations: a stair or holewarp byte keeps the source room's
//   high byte ($A1). Byte 0 is room $x00 when a stair, hole or warp uses it;
//   an unused byte 0 is no reference. OOSS v1 hooks can replace the target
//   with a 16-bit room or clear the high byte when returning from expanded rooms.
// - Grid neighbors: edge doors lead to +-1 / +-16 on the same $A1 page, with
//   no wrap across a row or page edge (DungeonNeighborRoom). Compiled OOSR
//   cardinal doors can redirect one half or both halves of an outer wall.
// - Teleport doors (door type 0x46 on an east or west wall): the edge
//   transition loads stair slot 4 (east, $02:B670 LDA $7EC004) or slot 3
//   (west, $02:B711 LDA $7EC003) instead of the grid neighbor.
// - Key-stair doors (0x20-0x26) lock a stair object; the stair object is the
//   link, not the door.
// - Holes: every fall runs DetermineConsequencesOfFalling, which costs a
//   heart in rooms listed in RoomsWithPitDamage ($07:94AA) and otherwise
//   loads the header holewarp ($07:94BA). A room's holewarp is live when it
//   has pit objects, pit tiles, tag-driven holes (RoomTag_TriggerHoles),
//   falling-floor overlords (0x0A-0x0F) or Ganon (0xD6, whose phase 3 spawns
//   overlords 0x0C-0x0F). Warp tiles ($07:D146) use the holewarp in any room.
//   Pit tiles include the bowls of large braziers (0x11C), entered by landing
//   from the room above: vanilla 0x31 drops into 0x77, whose braziers drop
//   into the Hera fairy room 0xA7 (Module07_07_0F_FallingFadeIn, $02:8EC3).

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "util/stop_token.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze {
class Rom;
namespace zelda3 {

class CustomObjectRenderSnapshot;
class PitDamageTable;
class Room;

inline constexpr int kDungeonRoomCount = 0x128;
inline constexpr int kMaxDungeonRoomCount = kMaxExpandedDungeonRooms;
// Legacy regular-entrance count (IDs 0x00-0x84). Expanded layouts use
// ActiveRegularEntranceCount (up to 0x100, or 0xFF when metadata specifies it).
inline constexpr int kDungeonEntranceCount = 0x85;
// Door type 0x46: tile attribute 0x89 on east and west walls.
inline constexpr uint8_t kTeleportDoorType = 0x46;

enum class RoomReferenceKind : uint8_t {
  kEntrance,          // Overworld entrance placed on a map.
  kHole,              // Overworld hole placed on a map.
  kSpawn,             // Spawn point (save/start location).
  kUnplacedEntrance,  // Entrance table row with no overworld placement.
  kDoor,              // Door from an adjacent room.
  kStair,             // Stair object resolved to a header slot.
  kHolewarp,          // Pits, holes or warp tiles using the header holewarp.
  kWarpTag,           // Project warp tag using header stair slots.
  kHeaderOnly,        // Header byte points here but nothing uses it.
  kProjectListing,    // Listed in the project's dungeon registry.
  kDungeonMap,        // Drawn on a dungeon's pause map (bank $0A room grids).
  kTeleportDoor,      // Door type 0x46 using header stair slot 3 or 4.
};

const char* RoomReferenceKindName(RoomReferenceKind kind);

// What a door does when Link walks through it.
enum class RoomDoorRole : uint8_t {
  kNeighbor,   // Edge transition to the grid neighbor.
  kTeleport,   // Type 0x46 on an east or west wall: stair slot 4 or 3.
  kExit,       // Leaves the dungeon (IsExitDoorType).
  kKeyStairs,  // Locks a stair object; the stair object is the link.
};
const char* RoomDoorRoleName(RoomDoorRole role);
bool IsOuterDoorPosition(int direction, int position);

enum class DungeonTransitionTrigger {
  kStair,
  kPit,
  kWarpTile,
  kEastDoor,
  kWestDoor
};

enum class DungeonTransitionMethod {
  kVanillaHeader,
  kOossOverride,
  kOossFallback,
  kOossUnstagedFallback,
  kUnsupported,
  kOosrCardinal,
  kOosrCardinalUnstaged,
};

struct DungeonTransitionResolution {
  int vanilla_destination = -1;
  int destination = -1;  // Unknown if the installed dispatcher cannot be read.
  int override_destination = -1;
  DungeonTransitionMethod method = DungeonTransitionMethod::kUnsupported;
};

// For an outer wall passage, follow the installed scroll handler for this
// wall half. No override means grid geometry applies. An unreadable installed
// dispatcher has a result with destination -1 and must not imply a grid link.
std::optional<DungeonTransitionResolution> ResolveCardinalDoor(
    const Room& room, int direction, uint8_t position);

const char* DungeonTransitionMethodName(DungeonTransitionMethod method);

// Read the effective compiled target of an active header trigger. Engine slot
// zero is the hole/warp, slots 1..4 are collision replay indices 0..3.
DungeonTransitionResolution ResolveDungeonTransition(
    const Rom& rom, int source_room, int engine_slot, uint8_t header_byte,
    DungeonTransitionTrigger trigger = DungeonTransitionTrigger::kStair);

// Per-room facts that decide the room's outgoing links. Plain data so tests
// can build them.
struct RoomLinkFacts {
  int room_id = 0;
  uint8_t blockset = 0;
  uint8_t tag1 = 0;
  uint8_t tag2 = 0;
  // Pit objects (room stream or layout), pit tiles in the drawn tilemaps or
  // custom collision.
  bool has_pits = false;
  // The only pit tiles are the bowls of large braziers (object 0x11C), which
  // Link enters only by landing there from the room above.
  bool pits_only_in_braziers = false;
  // Warp tile objects (including 0xFCF, drawn disabled and enabled at run
  // time), warp tiles in the drawn tilemaps or custom collision.
  bool has_warp_tiles = false;
  // Tag 1 or tag 2 is a vanilla "Holes" tag. CollectRoomLinks ignores a
  // hole tag that the project redefines as a warp tag.
  bool has_hole_tag = false;
  // Falling-floor overlord or Ganon; empty when none. Names the sprite.
  std::string hole_sprite;
  bool in_pit_damage_table = false;
  uint8_t holewarp_byte = 0;
  std::array<uint8_t, 4> stair_bytes{};
  // Filled by the ROM-backed collector. Hand-built facts use vanilla bytes.
  struct Transitions {
    std::array<DungeonTransitionResolution, 4> stairs;
    DungeonTransitionResolution pit, warp_tile, east_door, west_door;
  };
  std::optional<Transitions> transitions;
  // Header slots used by stair objects in this room.
  std::array<bool, 4> stair_slot_used{};
  std::array<bool, 4> stair_slot_estimated{};  // Placement order, not replay.
  struct Door {
    int direction = 0;  // zelda3::DoorDirection value.
    int along = 0;      // Tile coordinate along the wall.
    bool outer = false;
    RoomDoorRole role = RoomDoorRole::kNeighbor;
    uint8_t type = 0;  // zelda3::DoorType value.
    int tile_x = 0;
    int tile_y = 0;
    int source_index = -1;  // Index before filtering layer and swap markers.
    std::optional<DungeonTransitionResolution> cardinal;
  };
  std::vector<Door> doors;  // Every door except layer/dungeon swap markers.
};

// Cause chosen by the shared holewarp rules; presentation must not infer it
// again from raw tags (a project may redefine a vanilla hole tag).
enum class RoomHolewarpCause : uint8_t {
  kNone,
  kPits,
  kWarpTiles,
  kTag,
  kSprite,
};

struct RoomLink {
  int from = -1;
  int to = -1;      // 0x000-0x127, or -1 when the destination is not a room.
  int raw_to = -1;  // Destination before the range check.
  RoomReferenceKind kind = RoomReferenceKind::kDoor;
  int slot = -1;          // Header stair slot 0-3, or -1.
  int direction = -1;     // Door wall for door links, or -1.
  int door = -1;          // Index into RoomLinkFacts::doors for door links.
  bool strong = false;    // The game can take it.
  bool owner_ok = false;  // Same area: may carry dungeon ownership.
  std::string detail;
  RoomHolewarpCause holewarp_cause = RoomHolewarpCause::kNone;
  std::optional<DungeonTransitionResolution> transition;
};

// Facts of a room, or nullptr when `room_id` is not a room or not known.
using RoomLinkFactsLookup = std::function<const RoomLinkFacts*(int room_id)>;

// Every outgoing link of `room_id`: doors (mutual or one-sided), teleport
// doors, stairs, warp tags, the holewarp, and header bytes nothing uses.
// Links whose destination is not a room keep `raw_to` and have `to` = -1.
std::vector<RoomLink> CollectRoomLinks(
    int room_id, const RoomLinkFactsLookup& facts,
    const std::set<uint8_t>& warp_tag_ids = {},
    int room_count = kDungeonRoomCount);

bool IsDungeonRoomId(int room_id);
bool IsDungeonRoomId(int room_id, int room_count);
bool IsDungeonRoomId(const Rom& rom, int room_id);

// Grid neighbor for an edge transition, or -1 when it would leave the row or
// the $A1 page, or is not a room.
int DungeonNeighborRoom(int room_id, int direction,
                        int room_count = kDungeonRoomCount);

// ResolveHeaderDestinationRoom, or -1 when the result is not a room.
int CheckedHeaderDestinationRoom(int source_room_id, uint8_t header_byte,
                                 int room_count = kDungeonRoomCount);

// True only for a validated supported ZScream expanded entrance layout.
// ReadDungeonEntranceTarget rejects malformed layouts instead of falling back.
bool UsesExpandedEntranceTables(const Rom& rom);

struct DungeonEntranceTarget {
  int room_id = -1;  // Raw 16-bit room word; check IsDungeonRoomId.
  int dungeon_id = -1;
  bool expanded = false;  // Read from ZScream's bank $0F tables.
};

// Room and dungeon ID of entrance `entrance_id`, from the table the game
// reads.
std::optional<DungeonEntranceTarget> ReadDungeonEntranceTarget(const Rom& rom,
                                                               int entrance_id);

// True for objects whose tiles are pits (vanilla object IDs).
bool IsPitObjectId(int object_id);
// Warp tile 0xFCA and its disabled form 0xFCF.
bool IsWarpTileObjectId(int object_id);
// Vanilla "Holes" room tags (RoomTag_TriggerHoles and the chest holes).
bool IsHoleRoomTag(uint8_t tag);
// Pit (0x20, 0xB0-0xBD) and warp (0x4B) tile attributes, per the
// underworld TileBehavior table at $07:D7D8.
bool IsPitTileAttribute(uint8_t attribute);
bool IsWarpTileAttribute(uint8_t attribute);

// Facts available directly from the current editable room: header, placed
// objects, sprites, custom collision and door roles. Resolves destinations
// using the room's ROM without replaying staircase slots. Use the full
// collector below to include layout/drawn tiles and staircase replay.
RoomLinkFacts CollectLoadedRoomLinkFacts(const Room& room,
                                         const PitDamageTable* pit_table);

// Reads the link facts of `room`, which must be loaded with its objects and
// sprites (LoadRoomFromRom + LoadSprites). Draws the room's layout and
// objects without graphics to find pit and warp tiles. `pit_table` may be
// null (no room counts as a pit-damage room).
absl::StatusOr<RoomLinkFacts> CollectRoomLinkFacts(
    Rom* rom, const Room& room, const PitDamageTable* pit_table,
    const CustomObjectRenderSnapshot* custom_objects = nullptr,
    util::StopToken stop_token = {});

// Loads rooms on demand and keeps their link facts.
class RoomLinkFactsCache {
 public:
  explicit RoomLinkFactsCache(Rom* rom);
  ~RoomLinkFactsCache();
  RoomLinkFactsCache(const RoomLinkFactsCache&) = delete;
  RoomLinkFactsCache& operator=(const RoomLinkFactsCache&) = delete;

  // nullptr when `room_id` is not a room.
  const RoomLinkFacts* Get(int room_id);
  // Seed a runtime-selected layout before resolving reciprocal links.
  absl::Status UseRoom(const Room& room);
  RoomLinkFactsLookup AsLookup();
  // First load/scan failure, including a room reached indirectly by AsLookup.
  // Callers must check this before publishing a graph built with the lookup.
  const absl::Status& status() const { return status_; }
  int room_count() const { return static_cast<int>(facts_.size()); }

 private:
  Rom* rom_;
  std::unique_ptr<PitDamageTable> pit_table_;  // null when unreadable
  std::vector<std::optional<RoomLinkFacts>> facts_;
  absl::Status status_;
};

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_ROOM_LINKS_H_
