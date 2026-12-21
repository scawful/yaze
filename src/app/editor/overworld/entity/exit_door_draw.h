#pragma once

#include "absl/status/statusor.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"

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

// A large area's animation can straddle physical pages with distinct art.
inline int DoorArtPage(const zelda3::ExitDoorOverlayGeometry& door, int cell) {
  if (!door.has_door() || door.parent_map_id < 0 || door.parent_map_id >= 192 ||
      door.world_x < 0 || door.world_y < 0 || door.world_x >= 4096 ||
      door.world_y >= 4096 || cell < 0 || cell >= door.height_px / 16 * 2)
    return -1;
  const int x = door.world_x / 16 + cell % 2;
  const int y = door.world_y / 16 + cell / 2;
  if (x >= 256 || y >= 256)
    return -1;
  return door.parent_map_id / 64 * 64 + y / 32 * 8 + x / 32;
}

// The page owns its sheets and palette even when the entrance's parent
// spans a larger area. Missing page data must not borrow another page's art.
template <typename World>
inline std::optional<std::array<uint16_t, 256>> DoorArtPixels(
    const World& world, int page, uint16_t tile_id) {
  if (page < 0 || page >= world.materialized_map_count())
    return std::nullopt;
  const auto* map = world.overworld_map(page);
  if (!map || map->current_graphics().empty() || map->current_palette().empty())
    return std::nullopt;
  const auto& bank = world.tiles16_for_map_base(page);
  if (tile_id >= bank.size())
    return std::nullopt;
  const auto local = world.FindPageTile16Definition(page, tile_id);
  const auto& tile = local ? *local : bank[tile_id];
  // The renderer substitutes black for missing samples. Avoid presenting
  // incomplete page data as real art in the picker.
  for (int q = 0; q < 4; ++q) {
    const auto& info = zelda3::Tile16QuadrantInfo(tile, q);
    const size_t end =
        (info.id_ / 16) * 1024 + (info.id_ % 16) * 8 + 7 * 128 + 8;
    if (end > map->current_graphics().size() ||
        static_cast<size_t>((info.palette_ & 7) + 1) * 16 >
            map->current_palette().size())
      return std::nullopt;
  }
  return zelda3::RenderTile16Bgr555(tile, map->current_graphics(),
                                    map->current_palette());
}

template <typename Grid>
inline int DoorGroundTile(const Grid& grid, int x, int y) {
  if (x < 0 || y < 0 || x >= static_cast<int>(grid.size()) ||
      y >= static_cast<int>(grid[x].size()))
    return -1;
  return grid[x][y];
}
}  // namespace yaze::editor
