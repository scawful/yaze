#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_PATH_AUDIT_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_PATH_AUDIT_H_

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/minecart_audit.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
class Rom;
namespace zelda3 {

// Expanded OOSD v1 minecart door types (aligned with
// MINECART_DOORS_AND_SHUTTERS_SPEC / EXPANDED_OBJECTS_AND_DOORS_RFC):
//   0x80: minecart.portal_open    -> foot=passable, feather=passable, cart=passable
//   0x81: minecart.portal_shutter -> foot=blocked,  feather=blocked,  cart=passable
inline constexpr uint8_t kOosdMinecartPortalOpenDoorType = 0x80;
inline constexpr uint8_t kOosdMinecartPortalShutterDoorType = 0x81;

inline constexpr bool IsOosdMinecartPortalDoorType(uint8_t raw_type) {
  return raw_type == kOosdMinecartPortalOpenDoorType ||
         raw_type == kOosdMinecartPortalShutterDoorType;
}

inline constexpr bool IsOosdMinecartShutterDoorType(uint8_t raw_type) {
  return raw_type == kOosdMinecartPortalShutterDoorType;
}

enum class PathCapability : uint8_t {
  kFoot = 0,
  kFootFeather = 1,
  kFootFeatherCart = 2,
  kUnreachable = 3,
};

bool IsDungeonFootTerrain(uint8_t attribute);

const char* PathCapabilityName(PathCapability capability);

struct PathWitnessStep {
  int room_id = -1;
  int x = 0;
  int y = 0;
  int layer = 0;
  // One of: "start", "foot", "layer_stairs", "feather_jump", "board_cart",
  // "cart", "dismount_cart", "door", "cart_portal", "stair", "seam".
  std::string mode;
};

struct DungeonPathPortal {
  std::string id;
  // One of: "entrance", "door", "border_opening", "rail_seam", "stair",
  // "cart_stop", "chest".
  std::string kind;
  int room_id = -1;
  int x = 0;
  int y = 0;
  int layer = 0;
  // Walkable 2x2 Link-footprint anchor inside the room (-1 if none exists).
  int approach_x = -1;
  int approach_y = -1;
  int approach_layer = 0;
  // An inner door's other face (-1 if none). The door is reached, and left,
  // at either face: route legs chain through it once it is opened.
  int far_approach_x = -1;
  int far_approach_y = -1;
  // Connected minecart rail tile coordinate (-1 if none).
  int rail_x = -1;
  int rail_y = -1;
  uint8_t door_type = 0;
  // 0=North, 1=South, 2=West, 3=East, -1=none.
  int door_direction = -1;
  int door_position = -1;
  bool is_outer = false;
  bool is_minecart_portal = false;
  bool is_minecart_shutter = false;
  int target_room_id = -1;
  std::string label;
};

struct DungeonPortalPairSummary {
  int from_room_id = -1;
  int to_room_id = -1;
  std::string from_portal_id;
  std::string to_portal_id;
  PathCapability min_capability = PathCapability::kUnreachable;
  bool cart_connected = false;
  bool cart_crosses_hazard = false;
  int cart_rail_steps = 0;
  std::vector<PathWitnessStep> witness_path;
};

struct DungeonPathAuditFinding {
  // One of: "cart_bypass_on_foot", "cart_bypass_with_feather",
  // "unreachable_portal", "door_cart_mismatch".
  std::string code;
  MinecartAuditSeverity severity = MinecartAuditSeverity::kError;
  int room_id = -1;
  int target_room_id = -1;
  int x = -1;
  int y = -1;
  std::string from_portal_id;
  std::string to_portal_id;
  PathCapability min_capability = PathCapability::kUnreachable;
  std::string location;
  std::string finding_key;
  std::string message;
  std::vector<PathWitnessStep> witness_path;
};

struct DungeonPathAuditOptions {
  // Maximum pit/hazard gap width (in Tile8 units) jumpable with Roc's Feather.
  // Default 3 tiles (24px); >=4-tile (32px) chasms require a minecart.
  int feather_span_tiles = 3;
  int track_object_id = 0x31;
  int room_count = 0x128;
  bool include_inter_room = true;
  // Optional explicit entrance start point (e.g. from --entrance).
  int start_room_id = -1;
  int start_x = -1;
  int start_y = -1;
  int start_layer = 0;
};

// Pure in-memory room snapshot consumed by AuditDungeonPaths. Enables fast,
// deterministic unit testing without ROM I/O.
struct DungeonPathRoomInput {
  int room_id = 0;
  std::vector<RoomObject> objects;
  std::vector<Room::Door> doors;
  CustomCollisionMap custom_collision;
  // Upper (COLMAPA $7F2000) and lower (COLMAPB $7F3000) 64x64 attribute maps.
  std::array<uint8_t, 64 * 64> upper_collision{};
  std::array<uint8_t, 64 * 64> lower_collision{};
  bool has_collision_maps = false;
  // Resolved destination room IDs for staircase slots 0..3 (-1 if unused).
  std::array<int, 4> stair_targets = {-1, -1, -1, -1};
  // Collision replay's header slot for each entry in objects, excluding the
  // layout prefix. -1 means unresolved. Empty preserves the legacy ordinal
  // convention for callers supplying a precomputed synthetic input.
  std::vector<int> stair_slots_by_object;
  // Raw door index -> installed target. Missing means ordinary grid geometry,
  // -1 means the installed dispatcher could not be decoded.
  std::map<size_t, int> door_targets;
};

struct RoomPathAudit {
  int room_id = 0;
  bool has_collision_maps = false;
  bool has_minecart_rails = false;
  int walkable_cells_upper = 0;
  int walkable_cells_lower = 0;
  int pit_cells_upper = 0;
  int rail_cells = 0;
  int stop_tiles = 0;
  std::vector<DungeonPathPortal> portals;
  std::vector<DungeonPortalPairSummary> portal_pairs;
  std::vector<DungeonPathAuditFinding> findings;
};

struct DungeonPathAuditReport {
  int feather_span_tiles = 3;
  std::vector<RoomPathAudit> rooms;
  std::vector<DungeonPortalPairSummary> inter_room_pairs;
  std::vector<DungeonPathAuditFinding> inter_room_findings;
  std::vector<DungeonPathAuditFinding> all_findings;
};

// Runs the 3-capability-layer (foot, foot+feather, foot+feather+cart) path and
// cart-bypass audit across the supplied pre-loaded room inputs.
DungeonPathAuditReport AuditDungeonPaths(
    const std::vector<DungeonPathRoomInput>& room_inputs,
    const DungeonPathAuditOptions& options = {});

// Loads the requested rooms (including COLMAPA/COLMAPB, custom collision,
// doors, and staircase links) from `rom` and runs AuditDungeonPaths.
DungeonPathAuditReport AuditDungeonPathsFromRom(
    Rom* rom, const std::vector<int>& room_ids,
    const DungeonPathAuditOptions& options = {});

// Discovers the connected room cluster reachable from `entrance_id` via
// doors, stairs, and border rail seams (bounded to `max_rooms`). Populates
// `out_options` with the entrance spawn anchor when non-null.
std::vector<int> DiscoverDungeonRoomsFromEntrance(
    Rom* rom, int entrance_id, DungeonPathAuditOptions* out_options = nullptr,
    int max_rooms = 64);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_PATH_AUDIT_H_
