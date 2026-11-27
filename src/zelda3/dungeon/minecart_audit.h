#ifndef YAZE_ZELDA3_DUNGEON_MINECART_AUDIT_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_AUDIT_H_

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
class Rom;
namespace zelda3 {

enum class MinecartAuditSeverity : uint8_t {
  kError = 0,
  kWarning = 1,
  kInfo = 2,
};

const char* MinecartAuditSeverityName(MinecartAuditSeverity severity);

struct MinecartAuditFinding {
  std::string code;
  MinecartAuditSeverity severity = MinecartAuditSeverity::kError;
  int room_id = -1;
  int neighbor_room_id = -1;
  int x = -1;
  int y = -1;
  std::string message;
  std::string location;
  std::string finding_key;
};

struct MinecartSpriteAudit {
  int sprite_id = 0;
  int x = 0;
  int y = 0;
  int subtype = 0;
  int layer = 0;
  int tile_x = 0;
  int tile_y = 0;
  bool on_stop_tile = false;
};

struct MinecartAuditOptions {
  int track_object_id = 0x31;
  int minecart_sprite_id = 0xA3;
  bool include_track_objects_without_collision = false;
  // Rooms whose multiple disconnected rail components are intentionally
  // annotated/ignored.
  std::set<int> ignore_disconnected_rooms;
  // Emit additive kWarning style-hygiene checks (crowded_parallel_rails,
  // excessive_track_windiness, duplicate_track_object).
  bool include_style_warnings = true;
  // Total dungeon room count for grid-neighbor lookup (default 0x128).
  int room_count = 0x128;
};

// Pure in-memory room snapshot consumed by AuditMinecartRoomInputs. Allows
// deterministic unit testing of rail graph & seam topology without ROM I/O.
struct MinecartRoomInput {
  int room_id = 0;
  std::vector<RoomObject> objects;
  std::vector<Sprite> sprites;
  CustomCollisionMap custom_collision;
  // Optional 64x64 upper-layer drawn tile attribute map (from vanilla TILEATTR
  // replay). Zero-filled when unavailable (synthetic/blank ROMs).
  std::array<uint8_t, 64 * 64> base_tile_attributes{};
  bool has_base_tile_attributes = false;
};

struct RoomMinecartAudit {
  int room_id = 0;
  bool has_custom_collision_data = false;
  int track_collision_tiles = 0;
  int stop_tiles = 0;
  int switch_tiles = 0;
  int track_object_count = 0;
  int t_junction_object_count = 0;
  int resizable_track_object_count = 0;
  int track_component_count = 0;
  int min_parallel_rail_gap = -1;
  int track_bend_count = 0;
  std::set<int> track_object_subtypes;
  std::vector<MinecartSpriteAudit> minecart_sprites;
  std::vector<std::string> issues;
  std::vector<MinecartAuditFinding> findings;
};

struct MinecartAuditReport {
  std::vector<RoomMinecartAudit> rooms;
  std::vector<MinecartAuditFinding> seam_findings;
  std::vector<MinecartAuditFinding> all_findings;
};

// Run full minecart audit (legacy heuristics + direction-aware rail graph,
// stop bumper, disconnected component, and cross-room seam alignment checks)
// over pre-loaded room inputs.
MinecartAuditReport AuditMinecartRoomInputs(
    const std::vector<MinecartRoomInput>& room_inputs,
    const MinecartAuditOptions& options = {});

// Load the requested rooms from `rom` and run AuditMinecartRoomInputs.
MinecartAuditReport AuditMinecartRooms(
    Rom* rom, const std::vector<int>& room_ids,
    const MinecartAuditOptions& options = {});

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_MINECART_AUDIT_H_
