#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_DESIGN_AUDIT_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_DESIGN_AUDIT_H_

// Deterministic static design audit for dungeon rooms (z3ed
// `dungeon-design-audit`). The rules catch "dumb room errors" from the room's
// header, object, sprite, door and pot-item data before an emulator run is
// spent on them. The rule core is pure: it only reads DungeonDesignRoomInput,
// so tests (and other tools) can build inputs without a ROM.
//
// Rules (MULTI_SWARM_OVERSIGHT_2026-11-26 section 4, rules 1-4 and 6-9):
//   ceiling_oob_wrap
//   spiral_stair_anchor_mismatch
//   room_tag_contention_or_deadlock
//   freezor_missing_wall_socket
//   puzzle_grid_parity_violation
//   door_seam_and_duplicate_slot
//   pot_item_parity_drift
//   sprite_slot_order_conflict
//
// Not implemented here: rule 5 (wall_kit_tile_clobber) and rule 10
// (sealed_island_or_feather_bypass). Checks that need a rendered collision map
// (dry apron / dry floor walkability) are listed in
// DungeonDesignAuditReport::unmodeled_checks instead of being guessed.

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze {
class Rom;
namespace zelda3 {

inline constexpr char kRuleCeilingOobWrap[] = "ceiling_oob_wrap";
inline constexpr char kRuleSpiralStairAnchorMismatch[] =
    "spiral_stair_anchor_mismatch";
inline constexpr char kRuleRoomTagContentionOrDeadlock[] =
    "room_tag_contention_or_deadlock";
inline constexpr char kRuleFreezorMissingWallSocket[] =
    "freezor_missing_wall_socket";
inline constexpr char kRulePuzzleGridParityViolation[] =
    "puzzle_grid_parity_violation";
inline constexpr char kRuleDoorSeamAndDuplicateSlot[] =
    "door_seam_and_duplicate_slot";
inline constexpr char kRulePotItemParityDrift[] = "pot_item_parity_drift";
inline constexpr char kRuleSpriteSlotOrderConflict[] =
    "sprite_slot_order_conflict";

// Object ids the rules key on (see the oversight spec for their meaning).
inline constexpr int kDesignObjectCeiling = 0x0C0;
inline constexpr int kDesignObjectHostWall = 0x001;
inline constexpr int kDesignObjectSpiralStairA = 0x138;
inline constexpr int kDesignObjectSpiralStairB = 0x139;
inline constexpr int kDesignObjectFreezorSocket = 0xFF9;
inline constexpr int kDesignObjectKeyBlock = 0xF98;
inline constexpr int kDesignObjectStop = 0x05E;
inline constexpr int kDesignObjectPlate = 0xFD0;
inline constexpr int kDesignObjectSlidePit = 0x0A4;
inline constexpr int kDesignSpriteFreezor = 0xA1;
inline constexpr int kDesignSpriteStatue = 0x1C;
inline constexpr int kDesignSpritePushBlock = 0xD5;

enum class DungeonDesignSeverity : uint8_t { kInfo = 0, kWarning, kError };

const char* DungeonDesignSeverityName(DungeonDesignSeverity severity);

// The eight rule ids this build implements, in report order.
const std::vector<std::string>& DungeonDesignAuditRuleIds();

struct DungeonDesignObject {
  int id = 0;
  int x = 0;  // Tile8 units.
  int y = 0;
  int size = 0;
  int layer = 0;  // Object list (stream) 0..2.
  int order = 0;  // Position in the room's object order.
  // Footprint in Tile8 units. `has_bounds` is false for synthetic inputs; the
  // ceiling rule then assumes the 4x4 minimum footprint.
  bool has_bounds = false;
  int bx = 0;
  int by = 0;
  int bw = 0;
  int bh = 0;
  bool is_torch = false;   // ObjectOption::Torch (lightable torch table row).
  bool is_block = false;   // ObjectOption::Block (push block table row).
  bool is_switch = false;  // Name says "switch" (floor/star switches).
  bool is_solid_scenery = false;  // Name says wall or peg.
  int stair_slot = -1;  // Header slot from the collision replay, or unresolved.
};

struct DungeonDesignSprite {
  int index = 0;  // Slot order in the room's sprite list.
  int id = 0;
  int x = 0;  // Room tile16 units (0..31), as stored in the sprite stream.
  int y = 0;
  int subtype = 0;
  int layer = 0;
};

struct DungeonDesignDoor {
  int position = 0;   // 0..11.
  int direction = 0;  // DoorDirection: 0 N, 1 S, 2 W, 3 E.
  int type = 0;       // Raw door type byte (OOSD 0x80..0xFE allowed).
  std::optional<int> cardinal_target = std::nullopt;
};

struct DungeonDesignPotItem {
  int x = 0;  // Tile8 units.
  int y = 0;
  int item = 0;
};

struct DungeonDesignRoomInput {
  int room_id = 0;
  int tag1 = 0;
  int tag2 = 0;
  std::vector<DungeonDesignObject> objects;
  std::vector<DungeonDesignSprite> sprites;
  std::vector<DungeonDesignDoor> doors;
  std::vector<DungeonDesignPotItem> pot_items;
  // Destination rooms of header staircase slots 0..3, or -1 when unused.
  std::array<int, 4> stair_targets = {-1, -1, -1, -1};
  // Oracle's expanded dispatcher can route to a separately authored landing.
  std::array<bool, 4> stair_uses_expanded_dispatch{};
};

struct DungeonDesignFinding {
  std::string rule;
  DungeonDesignSeverity severity = DungeonDesignSeverity::kError;
  int room_id = 0;
  int x = -1;  // Tile8 location, -1 when the finding is room-wide.
  int y = -1;
  int related_room_id = -1;
  std::string message;
  std::string finding_key;
};

struct DungeonDesignRoomResult {
  int room_id = 0;
  int object_count = 0;
  int sprite_count = 0;
  int door_count = 0;
  int pot_item_count = 0;
  std::vector<DungeonDesignFinding> findings;
};

struct DungeonDesignAuditOptions {
  int room_count = 0x128;
  // Empty runs every rule; otherwise only the listed rule ids.
  std::set<std::string> rules;
};

struct DungeonDesignAuditReport {
  std::vector<std::string> rules_run;
  std::vector<DungeonDesignRoomResult> rooms;
  std::vector<DungeonDesignFinding> findings;
  int error_count = 0;
  int warning_count = 0;
  int info_count = 0;
  // Checks the rules cannot evaluate without a rendered collision map.
  std::vector<std::string> unmodeled_checks;
};

// Audits `rooms`. Findings are emitted only for rooms in `report_rooms`; the
// remaining inputs are context for cross-room rules (stairs, door seams).
DungeonDesignAuditReport AuditDungeonDesign(
    const std::vector<DungeonDesignRoomInput>& rooms,
    const std::set<int>& report_rooms,
    const DungeonDesignAuditOptions& options = {});

// Builds the pure audit input for one room from ROM data.
absl::StatusOr<DungeonDesignRoomInput> LoadDungeonDesignRoomInput(Rom* rom,
                                                                  int room_id);

// Neighbor rooms the cross-room rules need for `input` (stair targets and the
// grid neighbors behind its doors).
std::set<int> DungeonDesignContextRooms(const DungeonDesignRoomInput& input,
                                        int room_count);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_DESIGN_AUDIT_H_
