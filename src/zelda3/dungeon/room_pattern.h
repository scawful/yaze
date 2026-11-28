#ifndef YAZE_ZELDA3_DUNGEON_ROOM_PATTERN_H_
#define YAZE_ZELDA3_DUNGEON_ROOM_PATTERN_H_

#include <array>
#include <optional>
#include <string>
#include <vector>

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
absl::Status CheckDoorLayout(Rom& rom, int room, int layout, DoorDirection dir,
                             int slot, DoorType type);

class Room;
struct FurnishingAccess {
  std::array<bool, 4096> walkable{};
  WallPoint start;
  std::string origin;
};
absl::StatusOr<FurnishingAccess> ReadFurnishingAccess(
    Rom& rom, Room& room, int room_id, std::optional<int> entrance_id,
    std::optional<int> door_index, bool oracle);
// One reversible, same-plane walk to a 2x2 standing space beside every prop.
bool CanApproachFurnishings(const FurnishingAccess& access,
                            const std::vector<WallBounds>& solids,
                            const std::vector<WallBounds>& goals);
bool PatternIntersects(WallBounds a, WallBounds b);
bool InsideWallFloor(const std::vector<WallPoint>& polygon, WallBounds rect);

// Build native 4x4 super-square patches inside a closed orthogonal outline. Leave
// occupied cells and border fragments smaller than a native stamp alone.
std::vector<WallPiece> FillWallFloor(const WallOutline& outline,
                                     const std::vector<WallObstacle>& reserved,
                                     int surface_id);
}  // namespace yaze::zelda3
#endif
