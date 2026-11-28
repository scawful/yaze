#ifndef YAZE_ZELDA3_DUNGEON_WALL_COMPOSER_H_
#define YAZE_ZELDA3_DUNGEON_WALL_COMPOSER_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::zelda3 {

// All coordinates are Tile8. Edges follow the walkable side clockwise, so the
// four-cell wall face is outside the supplied floor boundary.
struct WallPoint {
  int x, y;
  bool operator==(const WallPoint&) const = default;
};

struct WallBounds {
  int x, y, width, height;
};

struct WallObstacle {
  WallBounds bounds;
  std::string label;
};

struct WallStair {
  WallPoint anchor;
  bool north;  // North merged stair $132, south separate-layer stair $F9C.
};

struct WallOutline {
  std::vector<WallPoint> vertices;
  bool closed = true;
  bool lower = true;
  int object_list = 0;
  std::vector<WallStair> stairs;
};

struct WallPiece {
  int id, size, object_list;
  WallBounds bounds;
};

absl::Status ValidateFloorOutline(const WallOutline& outline);

// The result is ordered for native drawing: corners, straight faces, stairs.
// Obstacles are explicit action clearances and/or fixtures from the target.
absl::StatusOr<std::vector<WallPiece>> ComposeDungeonWalls(
    const WallOutline& outline, const std::vector<WallObstacle>& obstacles);

}  // namespace yaze::zelda3
#endif
