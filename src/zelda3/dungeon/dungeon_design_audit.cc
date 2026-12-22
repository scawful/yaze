#include "zelda3/dungeon/dungeon_design_audit.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <tuple>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::zelda3 {
namespace {

using Lookup = std::map<int, const DungeonDesignRoomInput*>;

struct Rect {
  int x = 0;
  int y = 0;
  int w = 1;
  int h = 1;
};

bool Intersects(const Rect& a, const Rect& b) {
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h &&
         b.y < a.y + a.h;
}

Rect ObjectRect(const DungeonDesignObject& object, int default_w = 1,
                int default_h = 1) {
  if (object.has_bounds && object.bw > 0 && object.bh > 0) {
    return {object.bx, object.by, object.bw, object.bh};
  }
  return {object.x, object.y, default_w, default_h};
}

void Add(std::vector<DungeonDesignFinding>& out, const char* rule,
         DungeonDesignSeverity severity, int room_id, int x, int y,
         int related_room_id, std::string message) {
  DungeonDesignFinding finding;
  finding.rule = rule;
  finding.severity = severity;
  finding.room_id = room_id;
  finding.x = x;
  finding.y = y;
  finding.related_room_id = related_room_id;
  finding.message = std::move(message);
  finding.finding_key =
      absl::StrFormat("%s:%03X:%d:%d:%d", rule, room_id, x, y, related_room_id);
  out.push_back(std::move(finding));
}

// --- Rule: ceiling_oob_wrap -------------------------------------------------

void RuleCeilingOobWrap(const DungeonDesignRoomInput& room,
                        std::vector<DungeonDesignFinding>& out) {
  for (const auto& object : room.objects) {
    if (object.id != kDesignObjectCeiling) {
      continue;
    }
    const Rect rect = ObjectRect(object, 4, 4);
    if (rect.x + rect.w > 64 || rect.y + rect.h > 64) {
      Add(out, kRuleCeilingOobWrap, DungeonDesignSeverity::kError, room.room_id,
          rect.x, rect.y, -1,
          absl::StrFormat(
              "Ceiling 0x0C0 at (%d,%d) size %dx%d exceeds the 64x64 map "
              "(x+w=%d, y+h=%d); the draw wraps $7E2000 past row 63 into "
              "$7E4000 y=0.",
              rect.x, rect.y, rect.w, rect.h, rect.x + rect.w,
              rect.y + rect.h));
    }
  }
}

// --- Rule: spiral_stair_anchor_mismatch -------------------------------------

bool IsSpiralStair(const DungeonDesignObject& object) {
  return object.id == kDesignObjectSpiralStairA ||
         object.id == kDesignObjectSpiralStairB;
}

void RuleSpiralStairs(const DungeonDesignRoomInput& room, const Lookup& lookup,
                      std::vector<DungeonDesignFinding>& out) {
  for (const auto& stair : room.objects) {
    if (!IsSpiralStair(stair)) {
      continue;
    }
    if (stair.layer == 0) {
      const bool host = std::any_of(room.objects.begin(), room.objects.end(),
                                    [&](const DungeonDesignObject& o) {
                                      return o.id == kDesignObjectHostWall &&
                                             o.layer == 0 &&
                                             o.order < stair.order;
                                    });
      if (!host) {
        Add(out, kRuleSpiralStairAnchorMismatch, DungeonDesignSeverity::kError,
            room.room_id, stair.x, stair.y, -1,
            absl::StrFormat(
                "Spiral stair 0x%03X at (%d,%d) has no 0x001 host wall earlier "
                "in object list 0.",
                stair.id, stair.x, stair.y));
      }
    }

    const int partner_id = stair.id == kDesignObjectSpiralStairA
                               ? kDesignObjectSpiralStairB
                               : kDesignObjectSpiralStairA;
    if (stair.stair_slot < 0 ||
        stair.stair_slot >= static_cast<int>(room.stair_targets.size())) {
      if (std::any_of(room.stair_targets.begin(), room.stair_targets.end(),
                      [](int target) { return target >= 0; })) {
        Add(out, kRuleSpiralStairAnchorMismatch,
            DungeonDesignSeverity::kWarning, room.room_id, stair.x, stair.y, -1,
            "Spiral stair header slot is unresolved; cannot compare anchors.");
      }
      continue;
    }
    const int target = room.stair_targets[stair.stair_slot];
    if (target < 0) {
      Add(out, kRuleSpiralStairAnchorMismatch, DungeonDesignSeverity::kWarning,
          room.room_id, stair.x, stair.y, -1,
          absl::StrFormat("Spiral stair slot %d has no resolved destination; "
                          "check the runtime route.",
                          stair.stair_slot));
      continue;
    }
    if (target == room.room_id)
      continue;
    const auto it = lookup.find(target);
    if (it == lookup.end()) {
      continue;
    }
    const DungeonDesignRoomInput& other = *it->second;
    if (room.stair_uses_expanded_dispatch[stair.stair_slot]) {
      // The OOSS contract supplies only a destination. Even a working round
      // trip may have different anchors (Glacia CC <-> 12F). Native arrival
      // and reverse traversal are independent checks.
      Add(out, kRuleSpiralStairAnchorMismatch, DungeonDesignSeverity::kInfo,
          room.room_id, stair.x, stair.y, target,
          absl::StrFormat("Oracle transition resolves to room 0x%03X; "
                          "inspect the landing and return independently.",
                          target));
      continue;
    }
    const bool links_back =
        std::find(other.stair_targets.begin(), other.stair_targets.end(),
                  room.room_id) != other.stair_targets.end();
    if (!links_back) {
      continue;
    }
    std::vector<const DungeonDesignObject*> partners;
    for (const auto& o : other.objects) {
      if (o.id == partner_id && o.stair_slot >= 0 &&
          o.stair_slot < static_cast<int>(other.stair_targets.size()) &&
          other.stair_targets[o.stair_slot] == room.room_id) {
        partners.push_back(&o);
      }
    }
    const int anchor_x = stair.x & 0x7F;
    if (partners.empty()) {
      Add(out, kRuleSpiralStairAnchorMismatch, DungeonDesignSeverity::kWarning,
          room.room_id, stair.x, stair.y, target,
          absl::StrFormat("Spiral stair 0x%03X links to room 0x%03X, which "
                          "has no resolved return 0x%03X stair object.",
                          stair.id, target, partner_id));
      continue;
    }
    const bool aligned = std::any_of(partners.begin(), partners.end(),
                                     [&](const DungeonDesignObject* p) {
                                       return (p->x & 0x7F) == anchor_x;
                                     });
    if (!aligned) {
      Add(out, kRuleSpiralStairAnchorMismatch, DungeonDesignSeverity::kError,
          room.room_id, stair.x, stair.y, target,
          absl::StrFormat("Spiral stair 0x%03X anchor_x=%d (tile8) does not "
                          "match room 0x%03X partner 0x%03X anchor_x=%d.",
                          stair.id, anchor_x, target, partner_id,
                          partners.front()->x & 0x7F));
    }
  }
}

// --- Rule: room_tag_contention_or_deadlock ----------------------------------

bool IsFlag468Writer(int tag) {
  return tag == 0x04 || tag == 0x08 || tag == 0x16 || tag == 0x17 ||
         tag == 0x33;
}

bool IsPotObjectId(int id) {
  return id == 0xFAF || id == 0x0BC || id == 0x095;
}

void RuleRoomTags(const DungeonDesignRoomInput& room,
                  std::vector<DungeonDesignFinding>& out) {
  if (IsFlag468Writer(room.tag1) && IsFlag468Writer(room.tag2)) {
    Add(out, kRuleRoomTagContentionOrDeadlock, DungeonDesignSeverity::kError,
        room.room_id, -1, -1, -1,
        absl::StrFormat("tag1=0x%02X and tag2=0x%02X both write $0468; the "
                        "two tags contend for the same flag.",
                        room.tag1, room.tag2));
  }
  int triggers = 0;
  int torches = 0;
  for (const auto& object : room.objects) {
    if (object.is_switch || object.is_block || IsPotObjectId(object.id)) {
      ++triggers;
    }
    if (object.is_torch) {
      ++torches;
    }
  }
  for (const auto& sprite : room.sprites) {
    if (sprite.id == kDesignSpritePushBlock) {
      ++triggers;
    }
  }
  for (const int tag : {room.tag1, room.tag2}) {
    if ((tag == 0x16 || tag == 0x17) && triggers == 0) {
      Add(out, kRuleRoomTagContentionOrDeadlock, DungeonDesignSeverity::kError,
          room.room_id, -1, -1, -1,
          absl::StrFormat("Tag 0x%02X waits on a switch, block or pot but the "
                          "room has none: deadlock.",
                          tag));
    }
  }
  for (const int tag : {room.tag1, room.tag2}) {
    if (tag == 0x33 && torches < 4) {
      Add(out, kRuleRoomTagContentionOrDeadlock, DungeonDesignSeverity::kError,
          room.room_id, -1, -1, -1,
          absl::StrFormat("Tag 0x33 needs 4 lightable torches (kTorchData) but "
                          "the room has %d. Wall/floor lamps (0x120) do not "
                          "drive 0x33.",
                          torches));
      break;
    }
  }
}

// --- Rule: freezor_missing_wall_socket --------------------------------------

void RuleFreezorSockets(const DungeonDesignRoomInput& room,
                        std::vector<DungeonDesignFinding>& out) {
  std::vector<const DungeonDesignObject*> sockets;
  std::vector<const DungeonDesignObject*> corners;
  for (const auto& object : room.objects) {
    if (object.id == kDesignObjectFreezorSocket) {
      sockets.push_back(&object);
    } else if (object.id >= 0x100 && object.id <= 0x107) {
      corners.push_back(&object);
    }
  }
  std::vector<bool> claimed(sockets.size(), false);
  for (const auto& sprite : room.sprites) {
    if (sprite.id != kDesignSpriteFreezor) {
      continue;
    }
    const int fx = sprite.x * 2;
    const int fy = sprite.y * 2;
    int best = -1;
    int best_distance = 1 << 20;
    for (size_t i = 0; i < sockets.size(); ++i) {
      if (claimed[i]) {
        continue;
      }
      const int dx = std::abs(sockets[i]->x - fx);
      const int dy = fy - sockets[i]->y;
      if (dx <= 2 && dy >= 0 && dy <= 8 && dx + dy < best_distance) {
        best = static_cast<int>(i);
        best_distance = dx + dy;
      }
    }
    if (best < 0) {
      Add(out, kRuleFreezorMissingWallSocket, DungeonDesignSeverity::kError,
          room.room_id, fx, fy, -1,
          absl::StrFormat("Freezor sprite 0xA1 (slot %d) at tile8 (%d,%d) has "
                          "no 1:1 0xFF9 wall socket within 2 tiles across and "
                          "8 tiles above it.",
                          sprite.index, fx, fy));
      continue;
    }
    claimed[best] = true;
    const Rect socket = ObjectRect(*sockets[best]);
    for (const auto* corner : corners) {
      Rect near = ObjectRect(*corner);
      near.x -= 1;
      near.y -= 1;
      near.w += 2;
      near.h += 2;
      if (Intersects(socket, near)) {
        Add(out, kRuleFreezorMissingWallSocket, DungeonDesignSeverity::kError,
            room.room_id, socket.x, socket.y, -1,
            absl::StrFormat("Freezor socket 0xFF9 at (%d,%d) is not 1 tile "
                            "clear of concave corner 0x%03X at (%d,%d).",
                            socket.x, socket.y, corner->id, corner->x,
                            corner->y));
        break;
      }
    }
  }
  for (size_t i = 0; i < sockets.size(); ++i) {
    if (!claimed[i]) {
      Add(out, kRuleFreezorMissingWallSocket, DungeonDesignSeverity::kWarning,
          room.room_id, sockets[i]->x, sockets[i]->y, -1,
          absl::StrFormat("Orphaned Freezor socket 0xFF9 at (%d,%d) has no "
                          "matching 0xA1 sprite.",
                          sockets[i]->x, sockets[i]->y));
    }
  }
}

// --- Rule: puzzle_grid_parity_violation -------------------------------------

void RulePuzzleGridParity(const DungeonDesignRoomInput& room,
                          std::vector<DungeonDesignFinding>& out) {
  bool has_push_block = std::any_of(room.sprites.begin(), room.sprites.end(),
                                    [](const DungeonDesignSprite& s) {
                                      return s.id == kDesignSpritePushBlock;
                                    });
  has_push_block =
      has_push_block ||
      std::any_of(room.objects.begin(), room.objects.end(),
                  [](const DungeonDesignObject& o) { return o.is_block; });
  for (const auto& object : room.objects) {
    const bool puzzle_id =
        object.id == kDesignObjectKeyBlock || object.id == kDesignObjectStop ||
        object.id == kDesignObjectPlate || object.id == kDesignObjectSlidePit;
    if (has_push_block && puzzle_id &&
        ((object.x % 2) != 0 || (object.y % 2) != 0)) {
      Add(out, kRulePuzzleGridParityViolation, DungeonDesignSeverity::kWarning,
          room.room_id, object.x, object.y, -1,
          absl::StrFormat("0x%03X at odd tile8 (%d,%d) in a room with $D5 "
                          "push blocks; push blocks move on the even 16px "
                          "grid.",
                          object.id, object.x, object.y));
    }
    if (object.id == kDesignObjectStop) {
      const Rect stop = ObjectRect(object);
      for (const auto& other : room.objects) {
        if (!other.is_solid_scenery) {
          continue;
        }
        if (Intersects(stop, ObjectRect(other))) {
          Add(out, kRulePuzzleGridParityViolation,
              DungeonDesignSeverity::kError, room.room_id, object.x, object.y,
              -1,
              absl::StrFormat("Stop 0x05E at (%d,%d) overlaps wall/peg 0x%03X "
                              "at (%d,%d).",
                              object.x, object.y, other.id, other.x, other.y));
          break;
        }
      }
    }
  }
}

// --- Rule: door_seam_and_duplicate_slot -------------------------------------

bool IsShutterClassDoor(int type) {
  switch (type) {
    case 0x18:
    case 0x34:
    case 0x36:
    case 0x38:
    case 0x40:
    case 0x42:
    case 0x44:
    case 0x48:
    case 0x4A:
    case 0x81:  // OOSD minecart.portal_shutter
      return true;
    default:
      return false;
  }
}

// Doors that never pair with a door in the grid neighbor.
bool IsUnpairedDoor(const DungeonDesignDoor& door,
                    const DungeonDesignRoomInput& room) {
  if (door.type >= 0x80) {
    return false;
  }
  if (!IsRoomConnectionDoor(door, room.doors)) {
    return true;
  }
  if (door.type >= 0x20 && door.type <= 0x26) {
    return true;  // Key-stair doors lock a stair object.
  }
  if (door.type == kTeleportDoorType && door.direction >= 2) {
    return true;
  }
  return false;
}

const char* DirectionName(int direction) {
  switch (direction) {
    case 0:
      return "north";
    case 1:
      return "south";
    case 2:
      return "west";
    default:
      return "east";
  }
}

bool IsOuterSeamPartnerPosition(int dir_a, int pos_a, int pos_b) {
  if (pos_a < 0 || pos_a >= 12 || pos_b < 0 || pos_b >= 12) {
    return false;
  }
  // Outer doors on N/W walls (slots 0..5) pair with S/E outer slots (6..11)
  // across the room seam (+6 / -6 offset); inner divider slots do not cross.
  if (dir_a == 0 || dir_a == 2) {
    return pos_a < 6 && pos_b == pos_a + 6;
  }
  return pos_a >= 6 && pos_b == pos_a - 6;
}

void RuleDoorSeams(const DungeonDesignRoomInput& room, const Lookup& lookup,
                   const std::set<int>& report_rooms, int room_count,
                   std::vector<DungeonDesignFinding>& out) {
  std::map<std::pair<int, int>, std::vector<DoorType>> slot_types;
  for (const auto& door : room.doors) {
    slot_types[{door.direction, door.position}].push_back(
        static_cast<DoorType>(door.type));
  }
  for (const auto& [slot, types] : slot_types) {
    const int count = static_cast<int>(types.size());
    if (count > 1 && !(count == 2 && CanShareDoorSlot(types[0], types[1]))) {
      Add(out, kRuleDoorSeamAndDuplicateSlot, DungeonDesignSeverity::kError,
          room.room_id, -1, -1, -1,
          absl::StrFormat("%d doors share the %s wall slot pos=%d.", count,
                          DirectionName(slot.first), slot.second));
    }
  }
  for (const auto& door : room.doors) {
    if (IsUnpairedDoor(door, room)) {
      continue;
    }
    const int neighbor = door.cardinal_target.value_or(
        DungeonNeighborRoom(room.room_id, door.direction, room_count));
    if (neighbor < 0) {
      continue;
    }
    const auto it = lookup.find(neighbor);
    if (it == lookup.end()) {
      continue;
    }
    const DungeonDesignRoomInput& other = *it->second;
    const int opposite = door.direction ^ 1;
    std::vector<const DungeonDesignDoor*> facing;
    for (const auto& candidate : other.doors) {
      if (candidate.direction == opposite &&
          candidate.cardinal_target.value_or(DungeonNeighborRoom(
              neighbor, opposite, room_count)) == room.room_id &&
          !IsUnpairedDoor(candidate, other)) {
        facing.push_back(&candidate);
      }
    }
    const DungeonDesignDoor* partner = nullptr;
    for (const auto* candidate : facing) {
      if (IsOuterSeamPartnerPosition(door.direction, door.position,
                                     candidate->position)) {
        partner = candidate;
        break;
      }
    }
    if (partner == nullptr) {
      for (const auto* candidate : facing) {
        if (candidate->position == door.position) {
          partner = candidate;
          break;
        }
      }
    }
    // Symmetric findings are emitted once per seam when both sides report.
    const bool emit_symmetric =
        room.room_id < neighbor || !report_rooms.contains(neighbor);
    if (partner == nullptr) {
      if (facing.empty()) {
        Add(out, kRuleDoorSeamAndDuplicateSlot, DungeonDesignSeverity::kWarning,
            room.room_id, -1, -1, neighbor,
            absl::StrFormat("%s door pos=%d type=0x%02X has no %s door in "
                            "room 0x%03X.",
                            DirectionName(door.direction), door.position,
                            door.type, DirectionName(opposite), neighbor));
      } else if (emit_symmetric) {
        Add(out, kRuleDoorSeamAndDuplicateSlot, DungeonDesignSeverity::kError,
            room.room_id, -1, -1, neighbor,
            absl::StrFormat("%s door pos=%d does not align with room 0x%03X "
                            "%s door pos=%d.",
                            DirectionName(door.direction), door.position,
                            neighbor, DirectionName(opposite),
                            facing.front()->position));
      }
      continue;
    }
    if (emit_symmetric &&
        IsShutterClassDoor(door.type) != IsShutterClassDoor(partner->type)) {
      Add(out, kRuleDoorSeamAndDuplicateSlot, DungeonDesignSeverity::kWarning,
          room.room_id, -1, -1, neighbor,
          absl::StrFormat("Asymmetric seam: %s door pos=%d type=0x%02X pairs "
                          "with room 0x%03X type=0x%02X.",
                          DirectionName(door.direction), door.position,
                          door.type, neighbor, partner->type));
    }
  }
}

// --- Rule: pot_item_parity_drift --------------------------------------------

bool IsLiftableObjectId(int id) {
  switch (id) {
    case 0x095:
    case 0x096:
    case 0x0BC:
    case 0x0BD:
    case 0xF96:
    case 0xFAB:
    case 0xFAC:
    case 0xFAF:
    case 0xFB0:
    case 0xFC7:
      return true;
    default:
      return false;
  }
}

void RulePotParity(const DungeonDesignRoomInput& room,
                   std::vector<DungeonDesignFinding>& out) {
  std::set<std::pair<int, int>> pot_cells;
  std::vector<Rect> liftable_cover;
  for (const auto& object : room.objects) {
    if (!IsLiftableObjectId(object.id)) {
      continue;
    }
    const int count = (object.id == 0x095 || object.id == 0x0BC ||
                       object.id == 0x096 || object.id == 0x0BD)
                          ? object.size + 1
                          : 1;
    const bool down = object.id == 0x095 || object.id == 0x096;
    for (int i = 0; i < count; ++i) {
      const int cx = object.x + (down ? 0 : 2 * i);
      const int cy = object.y + (down ? 2 * i : 0);
      const int span = object.id == 0xFAF || object.id == 0xF96 ? 1
                       : object.id == 0xFAC                     ? 4
                                                                : 2;
      liftable_cover.push_back({cx, cy, span, span});
      if (IsPotObjectId(object.id)) {
        pot_cells.insert({cx, cy});
      }
    }
  }
  std::set<std::pair<int, int>> item_cells;
  for (const auto& item : room.pot_items) {
    item_cells.insert({item.x, item.y});
  }
  for (const auto& cell : pot_cells) {
    if (!item_cells.contains(cell)) {
      Add(out, kRulePotItemParityDrift, DungeonDesignSeverity::kWarning,
          room.room_id, cell.first, cell.second, -1,
          absl::StrFormat("Pot at (%d,%d) has no 1:1 pot_items entry.",
                          cell.first, cell.second));
    }
  }
  for (const auto& item : room.pot_items) {
    const Rect point{item.x, item.y, 1, 1};
    const bool covered =
        std::any_of(liftable_cover.begin(), liftable_cover.end(),
                    [&](const Rect& rect) { return Intersects(point, rect); });
    if (!covered) {
      Add(out, kRulePotItemParityDrift, DungeonDesignSeverity::kError,
          room.room_id, item.x, item.y, -1,
          absl::StrFormat("pot_items entry 0x%02X at (%d,%d) has no pot or "
                          "liftable object.",
                          item.item, item.x, item.y));
    }
  }
}

// --- Rule: sprite_slot_order_conflict ---------------------------------------

void RuleSpriteSlotOrder(const DungeonDesignRoomInput& room,
                         std::vector<DungeonDesignFinding>& out) {
  for (const auto& statue : room.sprites) {
    if (statue.id != kDesignSpriteStatue) {
      continue;
    }
    for (const auto& block : room.sprites) {
      if (block.id == kDesignSpritePushBlock && statue.index < block.index) {
        Add(out, kRuleSpriteSlotOrderConflict, DungeonDesignSeverity::kError,
            room.room_id, statue.x * 2, statue.y * 2, -1,
            absl::StrFormat("Statue 0x1C (slot %d) precedes push block 0xD5 "
                            "(slot %d); sprites run slot 15..0, so the "
                            "statue's STZ $0642 runs after the block writes "
                            "it.",
                            statue.index, block.index));
        return;
      }
    }
  }
}

bool RuleEnabled(const DungeonDesignAuditOptions& options, const char* rule) {
  return options.rules.empty() || options.rules.contains(rule);
}

}  // namespace

const char* DungeonDesignSeverityName(DungeonDesignSeverity severity) {
  switch (severity) {
    case DungeonDesignSeverity::kInfo:
      return "info";
    case DungeonDesignSeverity::kWarning:
      return "warning";
    case DungeonDesignSeverity::kError:
      return "error";
  }
  return "error";
}

const std::vector<std::string>& DungeonDesignAuditRuleIds() {
  static const std::vector<std::string> kRules = {
      kRuleCeilingOobWrap,
      kRuleSpiralStairAnchorMismatch,
      kRuleRoomTagContentionOrDeadlock,
      kRuleFreezorMissingWallSocket,
      kRulePuzzleGridParityViolation,
      kRuleDoorSeamAndDuplicateSlot,
      kRulePotItemParityDrift,
      kRuleSpriteSlotOrderConflict,
  };
  return kRules;
}

DungeonDesignAuditReport AuditDungeonDesign(
    const std::vector<DungeonDesignRoomInput>& rooms,
    const std::set<int>& report_rooms,
    const DungeonDesignAuditOptions& options) {
  DungeonDesignAuditReport report;
  for (const auto& rule : DungeonDesignAuditRuleIds()) {
    if (options.rules.empty() || options.rules.contains(rule)) {
      report.rules_run.push_back(rule);
    }
  }
  report.unmodeled_checks = {
      "spiral_stair_anchor_mismatch: >=4 tile8 walkable dry landing apron "
      "(needs rendered collision map)",
      "freezor_missing_wall_socket: >=4 tile8 dry south floor and solid north "
      "wall (needs rendered collision map)",
      "wall_kit_tile_clobber (rule 5): not implemented",
      "sealed_island_or_feather_bypass (rule 10): see dungeon-path-audit"};

  Lookup lookup;
  for (const auto& room : rooms) {
    lookup[room.room_id] = &room;
  }
  for (const int room_id : report_rooms) {
    const auto it = lookup.find(room_id);
    if (it == lookup.end()) {
      continue;
    }
    const DungeonDesignRoomInput& room = *it->second;
    DungeonDesignRoomResult result;
    result.room_id = room_id;
    result.object_count = static_cast<int>(room.objects.size());
    result.sprite_count = static_cast<int>(room.sprites.size());
    result.door_count = static_cast<int>(room.doors.size());
    result.pot_item_count = static_cast<int>(room.pot_items.size());
    auto& f = result.findings;
    if (RuleEnabled(options, kRuleCeilingOobWrap)) {
      RuleCeilingOobWrap(room, f);
    }
    if (RuleEnabled(options, kRuleSpiralStairAnchorMismatch)) {
      RuleSpiralStairs(room, lookup, f);
    }
    if (RuleEnabled(options, kRuleRoomTagContentionOrDeadlock)) {
      RuleRoomTags(room, f);
    }
    if (RuleEnabled(options, kRuleFreezorMissingWallSocket)) {
      RuleFreezorSockets(room, f);
    }
    if (RuleEnabled(options, kRulePuzzleGridParityViolation)) {
      RulePuzzleGridParity(room, f);
    }
    if (RuleEnabled(options, kRuleDoorSeamAndDuplicateSlot)) {
      RuleDoorSeams(room, lookup, report_rooms, options.room_count, f);
    }
    if (RuleEnabled(options, kRulePotItemParityDrift)) {
      RulePotParity(room, f);
    }
    if (RuleEnabled(options, kRuleSpriteSlotOrderConflict)) {
      RuleSpriteSlotOrder(room, f);
    }
    for (const auto& finding : f) {
      switch (finding.severity) {
        case DungeonDesignSeverity::kError:
          ++report.error_count;
          break;
        case DungeonDesignSeverity::kWarning:
          ++report.warning_count;
          break;
        case DungeonDesignSeverity::kInfo:
          ++report.info_count;
          break;
      }
      report.findings.push_back(finding);
    }
    report.rooms.push_back(std::move(result));
  }
  return report;
}

std::set<int> DungeonDesignContextRooms(const DungeonDesignRoomInput& input,
                                        int room_count) {
  std::set<int> rooms;
  for (const int target : input.stair_targets) {
    if (target >= 0 && target < room_count && target != input.room_id) {
      rooms.insert(target);
    }
  }
  for (const auto& door : input.doors) {
    if (IsUnpairedDoor(door, input))
      continue;
    const int neighbor = door.cardinal_target.value_or(
        DungeonNeighborRoom(input.room_id, door.direction, room_count));
    if (IsDungeonRoomId(neighbor, room_count) && neighbor != input.room_id) {
      rooms.insert(neighbor);
    }
  }
  return rooms;
}

absl::StatusOr<DungeonDesignRoomInput> LoadDungeonDesignRoomInput(Rom* rom,
                                                                  int room_id) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("A loaded ROM is required");
  }
  const int room_count = ResolveRoomCount(rom->vector());
  if (room_id < 0 || room_id >= room_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
  }
  Room room = LoadRoomFromRom(rom, room_id);
  if (!room.object_load_status().ok()) {
    return room.object_load_status();
  }
  room.LoadSprites(false);
  room.LoadPotItems();

  DungeonDesignRoomInput input;
  input.room_id = room_id;
  input.tag1 = static_cast<int>(room.tag1());
  input.tag2 = static_cast<int>(room.tag2());

  auto& dims = DimensionService::Get();
  int order = 0;
  for (const auto& object : room.GetTileObjects()) {
    DungeonDesignObject out;
    out.id = object.id_;
    out.x = object.x();
    out.y = object.y();
    out.size = object.size();
    out.layer = static_cast<int>(object.GetLayerValue());
    out.order = order++;
    const auto hit = dims.GetHitTestBounds(object);
    out.bx = std::get<0>(hit);
    out.by = std::get<1>(hit);
    out.bw = std::get<2>(hit);
    out.bh = std::get<3>(hit);
    out.has_bounds = out.bw > 0 && out.bh > 0;
    out.is_torch =
        (object.options() & ObjectOption::Torch) != ObjectOption::Nothing;
    out.is_block =
        (object.options() & ObjectOption::Block) != ObjectOption::Nothing;
    const std::string name = absl::AsciiStrToLower(GetObjectName(object.id_));
    out.is_switch = absl::StrContains(name, "switch");
    out.is_solid_scenery =
        absl::StrContains(name, "wall") || absl::StrContains(name, "peg");
    input.objects.push_back(out);
  }
  if (std::any_of(input.objects.begin(), input.objects.end(), IsSpiralStair)) {
    RoomLayout layout(rom);
    const auto status = layout.LoadLayout(room.layout_id());
    if (!status.ok())
      return status;
    const auto& prefix = layout.GetObjects();
    auto collision = MakeRoomCollisionInput(room);
    collision.objects.insert(collision.objects.begin(), prefix.begin(),
                             prefix.end());
    for (const auto& stair : ResolveVanillaStaircaseSlots(*rom, collision)) {
      if (stair.object_index >= prefix.size() && stair.slot &&
          !StaircaseTouchesCustomCollision(
              collision.objects[stair.object_index], room.custom_collision())) {
        input.objects[stair.object_index - prefix.size()].stair_slot =
            *stair.slot;
      }
    }
  }
  int sprite_index = 0;
  for (const auto& sprite : room.GetSprites()) {
    DungeonDesignSprite out;
    out.index = sprite_index++;
    out.id = sprite.id();
    out.x = sprite.x();
    out.y = sprite.y();
    out.subtype = sprite.subtype();
    out.layer = sprite.layer();
    input.sprites.push_back(out);
  }
  for (const auto& door : room.GetDoors()) {
    DungeonDesignDoor out;
    out.position = door.position;
    out.direction = static_cast<int>(door.direction);
    out.type = static_cast<int>(static_cast<uint8_t>(door.type));
    if (const auto redirect =
            ResolveCardinalDoor(room, out.direction, door.position))
      out.cardinal_target = redirect->destination;
    input.doors.push_back(out);
  }
  for (const auto& item : room.GetPotItems()) {
    DungeonDesignPotItem out;
    out.x = item.GetTileX();
    out.y = item.GetTileY();
    out.item = item.item;
    input.pot_items.push_back(out);
  }
  for (int slot = 0; slot < 4; ++slot) {
    const bool used = std::any_of(
        input.objects.begin(), input.objects.end(),
        [slot](const auto& object) { return object.stair_slot == slot; });
    if (room.staircase_room(slot) == 0 && !used) {
      continue;
    }
    const auto transition = ResolveDungeonTransition(*rom, room_id, slot + 1,
                                                     room.staircase_room(slot));
    if (IsDungeonRoomId(transition.destination, room_count)) {
      input.stair_targets[slot] = transition.destination;
    }
    input.stair_uses_expanded_dispatch[slot] =
        transition.method == DungeonTransitionMethod::kOossOverride ||
        (transition.destination >= 0 &&
         transition.destination != transition.vanilla_destination);
  }
  return input;
}

}  // namespace yaze::zelda3
