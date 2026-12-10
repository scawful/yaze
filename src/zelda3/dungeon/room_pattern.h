#ifndef YAZE_ZELDA3_DUNGEON_ROOM_PATTERN_H_
#define YAZE_ZELDA3_DUNGEON_ROOM_PATTERN_H_

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/wall_composer.h"

namespace yaze::zelda3 {

// Bounds and clearances are in room Tile8 units. Oracle track encodings are
// optional because the same IDs have other meanings in vanilla and other hacks.
struct PatternObject {
  std::string role, name;
  WallBounds bounds;
};
absl::StatusOr<PatternObject> DescribePatternObject(const RoomObject& object,
                                                    bool oracle);
absl::StatusOr<std::vector<WallObstacle>> CollisionRailBounds(Rom* rom,
                                                              int room);
// Geometry supplied by the ROM's fixed layout, before authored objects draw.
struct FixedLayoutShape {
  int layout_id;
  std::vector<WallPiece> structure;
  absl::Status Check(int room, WallBounds footprint, bool door) const;
};
absl::StatusOr<FixedLayoutShape> ReadFixedLayoutShape(Rom& rom, int layout_id);
bool IsLayoutFloor(const RoomObject& object);
absl::Status CheckFloorLayout(Rom& rom, int room, int layout,
                              const RoomObject& object);
struct DoorLayoutEvidence {
  std::string local = "unexamined";
  std::string receiving = "unexamined";
  int receiving_room = -1;
};
absl::Status CheckDoorLayout(Rom& rom, int room, int layout, DoorDirection dir,
                             int slot, DoorType type);
absl::Status CheckDoorLayout(Rom& rom, int room, int layout, DoorDirection dir,
                             int slot, DoorType type,
                             DoorLayoutEvidence* evidence);

class Room;
// Inspect the live door list so unsaved editor moves use the same slot rules
// as CLI placement. The optional index excludes the door being moved.
absl::Status CheckDoorSlotOccupancy(
    const Room& room, DoorDirection direction, uint8_t position, DoorType type,
    std::optional<size_t> moving = std::nullopt);
struct FurnishingAccess {
  std::array<bool, 4096> walkable{};
  WallPoint start;
  std::string origin;
};
absl::StatusOr<FurnishingAccess> ReadFurnishingAccess(
    Rom& rom, Room& room, int room_id, std::optional<int> entrance_id,
    std::optional<int> door_index, bool oracle);
absl::StatusOr<FurnishingAccess> ReadFurnishingAccess(
    Rom& rom, Room& room, int room_id, std::optional<int> entrance_id,
    std::optional<int> door_index, bool oracle, int* origin_plane);
// Top-left Tile8 of a 2x2 stand immediately inside the door frame.
WallPoint DoorApproachAnchor(int slot, DoorDirection dir, DoorType type);
// Reachability from the selected origin for each 2x2 stand on its plane.
std::array<bool, 4096> ReachableFurnishingAnchors(
    const FurnishingAccess& access, const std::vector<WallBounds>& solids);
// One reversible, same-plane walk to a 2x2 standing space beside every prop.
bool CanApproachFurnishings(const FurnishingAccess& access,
                            const std::vector<WallBounds>& solids,
                            const std::vector<WallBounds>& goals);
bool PatternIntersects(WallBounds a, WallBounds b);
bool InsideWallFloor(const std::vector<WallPoint>& polygon, WallBounds rect);

// A pit mask ($0C2/$0C3) clears BG1 floor that an earlier object in the same
// list drew. `mask_index`/`floor_index` index `after`; the floor comes first.
struct PitMaskFloorErasure {
  int mask_index = -1;
  int floor_index = -1;
  WallBounds overlap{0, 0, 0, 0};
};
// Mask-after-floor overlaps in `after` (one room's stream-ordered tile
// objects) that `before` lacks. Pairs compare by object id, position, size and
// list, so an edit that appends, moves or resizes a mask, or moves a floor
// ahead of one, reports each floor area it newly erases.
absl::StatusOr<std::vector<PitMaskFloorErasure>> FindNewPitMaskFloorErasures(
    const std::vector<RoomObject>& before,
    const std::vector<RoomObject>& after);

// Floor rectangle of a sunken-pit platform (Tile8 units) and the rim sides
// left open where it joins other floor. `gaps` are inclusive tile ranges
// along a closed side (x for north/south, y for east/west) with no rim.
struct PitPlatformSpec {
  enum Side { kNorth = 0, kSouth = 1, kWest = 2, kEast = 3 };
  int x = 0, y = 0, width = 0, height = 0;
  std::array<bool, 4> open{};
  std::array<std::vector<std::pair<int, int>>, 4> gaps;
  int list = 0;
  int floor_id = 0x0C4;
};
// Vanilla $2A / Oracle $C6 platform recipe: `floor_id` tiled into <=16x16
// 4x4-block objects, then one sized rim per closed side, one tile outside
// the floor: $029 above and $02A below (width size+3, runs of 3..18, corners
// included when the adjoining side is closed), $06B left and $06A right
// (height size+1, runs of 1..16). Width and height must be multiples of 4.
absl::StatusOr<std::vector<RoomObject>> BuildPitPlatformObjects(
    const PitPlatformSpec& spec);

// Build native 4x4 super-square patches inside a closed orthogonal outline. Leave
// occupied cells and border fragments smaller than a native stamp alone.
std::vector<WallPiece> FillWallFloor(const WallOutline& outline,
                                     const std::vector<WallObstacle>& reserved,
                                     int surface_id);
}  // namespace yaze::zelda3
#endif
