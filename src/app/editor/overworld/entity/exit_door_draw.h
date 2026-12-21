#pragma once

#include "absl/status/statusor.h"
#include "zelda3/overworld/overworld_exit.h"

namespace yaze::editor {

// Area bounds are inclusive. Only the overlay words may change.
inline absl::StatusOr<zelda3::OverworldExit> PlanExitDoorStyle(
    const zelda3::OverworldExit& row, zelda3::ExitDoorOverlayStyle style, int x,
    int y, int max_x, int max_y) {
  if (row.deleted_ || row.is_hole_ || row.room_id_ == 0xFFFF ||
      row.authoring_placement_id)
    return absl::FailedPreconditionError("Select an editable return.");
  if ((row.door_type_1_ && row.door_type_2_) ||
      ((row.door_type_1_ | row.door_type_2_) & 0x6001))
    return absl::FailedPreconditionError(
        "Preserve custom door words. Review the return record.");
  auto next = row;
  if (style == zelda3::ExitDoorOverlayStyle::kNone) {
    next.door_type_1_ = next.door_type_2_ = 0;
    return next;
  }
  if (x < 0 || y < 0 || x > 63 || y > 63 || max_x < 0 || max_y < 0 ||
      max_x > 63 || max_y > 63)
    return absl::OutOfRangeError("Select a tile inside this area.");
  zelda3::EncodeExitDoorOverlay(style, x, y, &next.door_type_1_,
                                &next.door_type_2_);
  const auto decoded = zelda3::DecodeExitDoorOverlay(next);
  if (decoded.style != style || decoded.local_tile_x != x ||
      decoded.local_tile_y != y)
    return absl::InvalidArgumentError(
        "This door style cannot draw at the origin.");
  if (x + decoded.width_px / 16 > max_x + 1 ||
      y + decoded.height_px / 16 > max_y + 1)
    return absl::OutOfRangeError("The full door must fit inside this area.");
  return next;
}

inline absl::StatusOr<zelda3::OverworldExit> PlanExitDoorDraw(
    const zelda3::OverworldExit& row, int x, int y, int max_x, int max_y) {
  const auto geom = zelda3::DecodeExitDoorOverlay(row);
  if (!geom.has_door())
    return absl::FailedPreconditionError("Select an editable door overlay.");
  return PlanExitDoorStyle(row, geom.style, x, y, max_x, max_y);
}

// Snap and drag share the game's parent-map origin. Reject impossible
// positions before the legacy encoder can silently clamp or shift the door.
inline absl::StatusOr<zelda3::OverworldExit> PlanExitDoorAtPixel(
    const zelda3::OverworldExit& row, zelda3::ExitDoorOverlayStyle style, int x,
    int y, const zelda3::Overworld& world) {
  const int parent = zelda3::ResolveExitParentMapId(row, &world);
  if (parent < 0 || parent >= zelda3::kExpandedMapCount || x < 0 || y < 0 ||
      x >= 4096 || y >= 4096)
    return absl::OutOfRangeError("Select a valid return area.");
  int max_x = 0, max_y = 0;
  zelda3::GetExitAreaTileBounds(parent, &world, &max_x, &max_y);
  return PlanExitDoorStyle(row, style, (x + 8) / 16 - (parent % 8) * 32,
                           (y + 8) / 16 - ((parent % 64) / 8) * 32, max_x,
                           max_y);
}

template <typename Grid>
inline int DoorGroundTile(const Grid& grid, int x, int y) {
  if (x < 0 || y < 0 || x >= static_cast<int>(grid.size()) ||
      y >= static_cast<int>(grid[x].size()))
    return -1;
  return grid[x][y];
}
}  // namespace yaze::editor
