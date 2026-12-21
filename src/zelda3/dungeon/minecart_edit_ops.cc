#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/minecart_switch_channel.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {

namespace {

bool IsValidAlignedTile(int tile_x, int tile_y) {
  return tile_x >= 0 && tile_x <= 62 && tile_y >= 0 && tile_y <= 62 &&
         (tile_x & 1) == 0 && (tile_y & 1) == 0;
}

bool IsValidStopTile(uint8_t tile) {
  return tile >= 0xB7 && tile <= 0xBA;
}

uint8_t StopTileForDeparture(uint8_t depart_dir) {
  switch (depart_dir) {
    case kMinecartDirNorth:
      return 0xB8;  // StopSouth -> departs North
    case kMinecartDirSouth:
      return 0xB7;  // StopNorth -> departs South
    case kMinecartDirWest:
      return 0xBA;  // StopEast -> departs West
    case kMinecartDirEast:
      return 0xB9;  // StopWest -> departs East
    default:
      return 0;
  }
}

bool HasActiveRouteStart(std::span<const MinecartTrackStart> starts,
                         int route_id) {
  for (const auto& start : starts) {
    if (start.id == route_id && start.room_id > 0) {
      return true;
    }
  }
  return false;
}

bool IsHomeDockPosition(std::span<const MinecartTrackStart> starts,
                        int route_id, int room_id, int tile_x, int tile_y) {
  for (const auto& start : starts) {
    if (start.id != route_id || start.room_id != room_id) {
      continue;
    }
    auto local = MinecartStartLocalTileCoords(start);
    if (local && local->first == tile_x && local->second == tile_y) {
      return true;
    }
  }
  return false;
}

bool SpriteOccupiesCell(const std::vector<Sprite>& sprites, int tile_x,
                        int tile_y, std::optional<size_t> skip_index) {
  for (size_t i = 0; i < sprites.size(); ++i) {
    if (skip_index && *skip_index == i) {
      continue;
    }
    const auto& s = sprites[i];
    if (s.deleted() || s.layer() != 0) {
      continue;
    }
    if (s.x() * 2 == tile_x && s.y() * 2 == tile_y) {
      return true;
    }
  }
  return false;
}

uint8_t VisualObjectColTile(const RoomObject& obj) {
  const int sub = obj.size_ & 0x1F;
  if (obj.id_ == kMinecartTrackObjectId) {
    switch (sub) {
      case 0:
      case 7:
        return 0xB0;
      case 1:
      case 6:
        return 0xB1;
      case 2:
      case 8:
        return 0xB2;
      case 3:
      case 9:
        return 0xB4;
      case 4:
      case 10:
        return 0xB3;
      case 5:
      case 11:
        return 0xB5;
      case 12:
      case 14:
        return 0xB6;
      default:
        return 0;
    }
  }
  if (obj.id_ == kMinecartTJunctionObjectId) {
    switch (sub) {
      case 3:
      case 7:
        return 0xBC;
      case 4:
      case 8:
        return 0xBB;
      case 5:
      case 9:
        return 0xBE;
      case 6:
      case 10:
        return 0xBD;
      default:
        return 0;
    }
  }
  if (IsResizableHorizontalMinecartTrack(obj.id_)) {
    return 0xB0;
  }
  if (IsResizableVerticalMinecartTrack(obj.id_)) {
    return 0xB1;
  }
  return 0;
}

std::optional<std::pair<int, uint8_t>> VisualForPorts(uint8_t ports,
                                                      RailStrokeStyle style,
                                                      uint8_t* out_collision) {
  const bool pit = (style == RailStrokeStyle::kPit);
  switch (ports) {
    case kMinecartDirWest | kMinecartDirEast:
      *out_collision = 0;  // Handled by $57/$59 straight runtime collision
      return std::make_pair(pit ? 0x57 : 0x59, uint8_t{0});
    case kMinecartDirNorth | kMinecartDirSouth:
      *out_collision = 0;  // Handled by $58/$5A straight runtime collision
      return std::make_pair(pit ? 0x58 : 0x5A, uint8_t{0});
    case kMinecartDirSouth | kMinecartDirEast:
      *out_collision = 0xB2;
      return std::make_pair(kMinecartTrackObjectId,
                            static_cast<uint8_t>(pit ? 2 : 8));
    case kMinecartDirSouth | kMinecartDirWest:
      *out_collision = 0xB4;
      return std::make_pair(kMinecartTrackObjectId,
                            static_cast<uint8_t>(pit ? 3 : 9));
    case kMinecartDirNorth | kMinecartDirEast:
      *out_collision = 0xB3;
      return std::make_pair(kMinecartTrackObjectId,
                            static_cast<uint8_t>(pit ? 4 : 10));
    case kMinecartDirNorth | kMinecartDirWest:
      *out_collision = 0xB5;
      return std::make_pair(kMinecartTrackObjectId,
                            static_cast<uint8_t>(pit ? 5 : 11));
    case kMinecartDirNorth | kMinecartDirWest | kMinecartDirEast:
      *out_collision = 0xBC;
      return std::make_pair(kMinecartTJunctionObjectId,
                            static_cast<uint8_t>(pit ? 7 : 3));
    case kMinecartDirSouth | kMinecartDirWest | kMinecartDirEast:
      *out_collision = 0xBB;
      return std::make_pair(kMinecartTJunctionObjectId,
                            static_cast<uint8_t>(pit ? 8 : 4));
    case kMinecartDirNorth | kMinecartDirSouth | kMinecartDirEast:
      *out_collision = 0xBE;
      return std::make_pair(kMinecartTJunctionObjectId,
                            static_cast<uint8_t>(pit ? 9 : 5));
    case kMinecartDirNorth | kMinecartDirSouth | kMinecartDirWest:
      *out_collision = 0xBD;
      return std::make_pair(kMinecartTJunctionObjectId,
                            static_cast<uint8_t>(pit ? 10 : 6));
    case kMinecartDirAll:
      *out_collision = 0xB6;
      return std::make_pair(kMinecartTrackObjectId,
                            static_cast<uint8_t>(pit ? 14 : 12));
    default:
      return std::nullopt;
  }
}

uint8_t CardinalStepDir(int x0, int y0, int x1, int y1) {
  if (x1 == x0 && y1 < y0)
    return kMinecartDirNorth;
  if (x1 == x0 && y1 > y0)
    return kMinecartDirSouth;
  if (y1 == y0 && x1 < x0)
    return kMinecartDirWest;
  if (y1 == y0 && x1 > x0)
    return kMinecartDirEast;
  return kMinecartDirNone;
}

bool CellHasCustomStopOrSwitch(const CustomCollisionMap& col, int tx, int ty) {
  const int idx = ty * 64 + tx;
  if (!col.HasOverride(idx)) {
    return false;
  }
  const uint8_t tile = col.tiles[idx];
  return (tile >= 0xB7 && tile <= 0xBA) || (tile >= 0xD0 && tile <= 0xD3);
}

bool CellInFootprint(const std::set<std::pair<int, int>>& footprint, int x,
                     int y) {
  return footprint.find({x, y}) != footprint.end();
}

}  // namespace

absl::StatusOr<MinecartDockEditPlan> PlanAttachReturnDock(
    const Room& room, int tile_x, int tile_y, int route_id, uint8_t stop_tile,
    std::span<const MinecartTrackStart> starts,
    const MinecartNetworkModel* network) {
  if (route_id < 0 || route_id >= kMinecartTrackSlotCount) {
    return absl::InvalidArgumentError("Route ID out of 0..31 range");
  }
  if (!HasActiveRouteStart(starts, route_id)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Route %d has no active start in the track start table", route_id));
  }
  if (!IsValidAlignedTile(tile_x, tile_y)) {
    return absl::InvalidArgumentError(
        "Return dock coordinates must be 16px-aligned (even 0..62)");
  }
  if (!IsValidStopTile(stop_tile)) {
    return absl::InvalidArgumentError("Return dock stop_tile must be $B7..$BA");
  }

  MinecartDockEditPlan plan;
  plan.room_id = room.id();
  plan.route_id = route_id;
  plan.tile_x = tile_x;
  plan.tile_y = tile_y;
  plan.stop_tile = stop_tile;
  plan.sprites_after = room.GetSprites();
  plan.collision_after = room.custom_collision();

  if (SpriteOccupiesCell(plan.sprites_after, tile_x, tile_y, std::nullopt)) {
    return absl::FailedPreconditionError(
        "Another sprite already occupies that dock tile");
  }

  for (const auto& s : plan.sprites_after) {
    if (!s.deleted() && s.id() == kMinecartSpriteId &&
        s.subtype() == route_id) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X already has a $A3 placement for route %d; move it "
          "instead",
          room.id(), route_id));
    }
  }

  const size_t offset = static_cast<size_t>(tile_y * 64 + tile_x);
  // Attaching to an existing matching bumper is intentional. A different
  // authored tile (including explicit floor zero) cannot be recovered later.
  if (plan.collision_after.HasOverride(offset) &&
      plan.collision_after.tiles[offset] != stop_tile) {
    return absl::FailedPreconditionError(
        "Choose a rail without custom collision or match the existing stop");
  }

  // Append $A3 with route_id (layer 0, 16px sprite tile coordinates).
  plan.sprites_after.emplace_back(kMinecartSpriteId, tile_x / 2, tile_y / 2,
                                  route_id, 0);
  plan.collision_after.SetOverride(offset, stop_tile);

  if (network != nullptr) {
    if (const auto* route = network->FindRoute(route_id)) {
      if (std::find(route->connected_rooms.begin(),
                    route->connected_rooms.end(),
                    room.id()) == route->connected_rooms.end()) {
        plan.warnings.push_back(absl::StrFormat(
            "Room 0x%03X is not currently reachable on route %d's connected "
            "rail trace",
            room.id(), route_id));
      }
    }
  }

  return plan;
}

bool HasConsistentDockStart(const Room& room,
                            std::span<const MinecartTrackStart> starts,
                            int route_id) {
  if (route_id < 0 || route_id >= kMinecartTrackSlotCount)
    return false;
  bool found = false;
  for (const auto& start : starts) {
    if (start.id != route_id)
      continue;
    if (found || start.room_id >= kMaxExpandedDungeonRooms ||
        start.start_x % 16 || start.start_y % 16 ||
        !MinecartStartLocalTileCoords(start)) {
      return false;
    }
    found = true;
    if (start.room_id != room.id())
      continue;

    // A table-only edit can reclassify a stranded home as a return.
    // Require one actual matching cart at the designated local home.
    const auto [x, y] = *MinecartStartLocalTileCoords(start);
    int matches = 0;
    for (const auto& sprite : room.GetSprites()) {
      if (!sprite.deleted() && sprite.id() == kMinecartSpriteId &&
          sprite.subtype() == route_id && sprite.x() * 2 == x &&
          sprite.y() * 2 == y) {
        ++matches;
      }
    }
    if (matches != 1)
      return false;
  }
  return found;
}

absl::Status ValidateRemoteDockHome(Rom& rom, const MinecartTrackStart& start,
                                    const Room* authored) {
  if (!rom.is_loaded() || start.room_id <= 0 ||
      start.room_id >= ResolveRoomCount(rom.vector())) {
    return absl::FailedPreconditionError("Invalid home room for this route");
  }
  const auto check = [&](const Room& home) -> absl::Status {
    if (home.id() != start.room_id || home.rom() != &rom ||
        !HasConsistentDockStart(home, std::span(&start, 1), start.id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Check route %d in room 0x%03X. Its start must match one home cart.",
          start.id, start.room_id));
    }
    return absl::OkStatus();
  };
  if (authored && (authored->AreSpritesLoaded() || authored->sprites_dirty())) {
    return check(*authored);
  }
  Room cold(start.room_id, &rom);
  cold.LoadSprites(false);
  if (!cold.AreSpritesLoaded()) {
    return absl::FailedPreconditionError("Cannot read the home room's carts");
  }
  return check(cold);
}

absl::StatusOr<MinecartDockEditPlan> PlanMoveReturnDock(
    const Room& room, int source_tile_x, int source_tile_y, int dest_tile_x,
    int dest_tile_y, int route_id, uint8_t dest_stop_tile,
    std::span<const MinecartTrackStart> starts,
    const MinecartNetworkModel* network) {
  if (!IsValidAlignedTile(source_tile_x, source_tile_y) ||
      !IsValidAlignedTile(dest_tile_x, dest_tile_y)) {
    return absl::InvalidArgumentError(
        "Dock source and destination must be 16px-aligned (even 0..62)");
  }
  if (!IsValidStopTile(dest_stop_tile)) {
    return absl::InvalidArgumentError("Destination stop_tile must be $B7..$BA");
  }
  if (!HasConsistentDockStart(room, starts, route_id)) {
    return absl::FailedPreconditionError(
        "Check the route start and matching home cart "
        "before moving a return dock.");
  }
  if (IsHomeDockPosition(starts, route_id, room.id(), source_tile_x,
                         source_tile_y)) {
    return absl::FailedPreconditionError(
        "Home dock belongs to .TrackStartingRooms and cannot be moved with "
        "Move Return Dock");
  }

  MinecartDockEditPlan plan;
  plan.room_id = room.id();
  plan.route_id = route_id;
  plan.tile_x = dest_tile_x;
  plan.tile_y = dest_tile_y;
  plan.stop_tile = dest_stop_tile;
  plan.sprites_after = room.GetSprites();
  plan.collision_after = room.custom_collision();

  std::optional<size_t> dock_idx;
  for (size_t i = 0; i < plan.sprites_after.size(); ++i) {
    const auto& s = plan.sprites_after[i];
    if (s.deleted() || s.id() != kMinecartSpriteId) {
      continue;
    }
    if (s.x() * 2 == source_tile_x && s.y() * 2 == source_tile_y) {
      // Clearing a shared source stop would strand the other route.
      if (s.subtype() != route_id) {
        if (s.layer() == 0) {
          return absl::FailedPreconditionError(
              "Another cart route uses the source stop");
        }
        continue;
      }
      if (s.layer() != 0) {
        return absl::FailedPreconditionError(
            "Select a return dock on the upper layer");
      }
      if (dock_idx) {
        return absl::FailedPreconditionError(
            "Multiple matching $A3 placements occupy source cell");
      }
      dock_idx = i;
    }
  }
  if (!dock_idx) {
    return absl::NotFoundError(
        absl::StrFormat("No $A3 placement for route %d found at 0x%03X (%d,%d)",
                        route_id, room.id(), source_tile_x, source_tile_y));
  }

  if (SpriteOccupiesCell(plan.sprites_after, dest_tile_x, dest_tile_y,
                         dock_idx)) {
    return absl::FailedPreconditionError(
        "Destination cell is occupied by another sprite");
  }

  const size_t dest_offset =
      static_cast<size_t>(dest_tile_y * 64 + dest_tile_x);
  // Moving away clears the stop. A saved dock has no field for restoring
  // a previous override under it, even when that override is a rail.
  if (plan.collision_after.HasOverride(dest_offset)) {
    return absl::FailedPreconditionError(
        "This cell has custom collision. Choose an unmodified rail");
  }

  // Mutate sprite position in place to preserve sprite list order.
  plan.sprites_after[*dock_idx].set_x(dest_tile_x / 2);
  plan.sprites_after[*dock_idx].set_y(dest_tile_y / 2);

  // Clear old stop override so underlying rail works natively at the old dock.
  const size_t src_offset =
      static_cast<size_t>(source_tile_y * 64 + source_tile_x);
  if (plan.collision_after.HasOverride(src_offset) &&
      IsValidStopTile(plan.collision_after.tiles[src_offset])) {
    plan.collision_after.ClearOverride(src_offset);
  }
  plan.collision_after.SetOverride(dest_offset, dest_stop_tile);

  if (network != nullptr) {
    if (const auto* r = network->FindRoom(room.id())) {
      const uint8_t underlying = r->RailTileAt(dest_tile_x, dest_tile_y, 0);
      if (MinecartCollisionTileDirMask(underlying) == 0) {
        plan.warnings.push_back(absl::StrFormat(
            "Destination (%d,%d) has no underlying rail object or collision",
            dest_tile_x, dest_tile_y));
      }
    }
  }

  return plan;
}

std::vector<MinecartDockCandidate> FindCandidateReturnDockCells(
    const Room& room, int route_id, int current_x, int current_y) {
  (void)route_id;
  MinecartNetworkModel model =
      BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
  const auto* view = model.FindRoom(room.id());
  std::vector<MinecartDockCandidate> out;
  if (!view) {
    return out;
  }

  const auto& sprites = room.GetSprites();
  for (int y = 0; y <= 62; y += 2) {
    for (int x = 0; x <= 62; x += 2) {
      const uint8_t tile = view->RailTileAt(x, y, 0);
      if (MinecartCollisionTileDirMask(tile) == kMinecartDirNone) {
        continue;
      }
      const bool is_cur = (x == current_x && y == current_y);
      if (!is_cur && room.custom_collision().HasOverride(y * 64 + x)) {
        continue;
      }
      if (!is_cur && SpriteOccupiesCell(sprites, x, y, std::nullopt)) {
        continue;
      }
      uint8_t stop_tile = 0;
      if (IsValidStopTile(tile)) {
        stop_tile = tile;
      } else {
        // Infer departure direction from neighboring floor-0 rail cells.
        uint8_t open_dirs = 0;
        const std::array<std::tuple<uint8_t, int, int>, 4> kNeighbors = {{
            {kMinecartDirNorth, x, y - 2},
            {kMinecartDirSouth, x, y + 2},
            {kMinecartDirWest, x - 2, y},
            {kMinecartDirEast, x + 2, y},
        }};
        for (const auto& [dir, nx, ny] : kNeighbors) {
          if (nx < 0 || ny < 0 || nx > 62 || ny > 62) {
            continue;
          }
          const uint8_t ntile = view->RailTileAt(nx, ny, 0);
          if (MinecartCollisionTileDirMask(ntile) & OppositeMinecartDir(dir)) {
            open_dirs |= dir;
          }
        }
        // Only infer cleanly at rail ends (1 open neighbor) or first port.
        if (open_dirs == kMinecartDirNorth || open_dirs == kMinecartDirSouth ||
            open_dirs == kMinecartDirWest || open_dirs == kMinecartDirEast) {
          stop_tile = StopTileForDeparture(open_dirs);
        } else if (open_dirs & kMinecartDirEast) {
          stop_tile = 0xB9;
        } else if (open_dirs & kMinecartDirWest) {
          stop_tile = 0xBA;
        } else if (open_dirs & kMinecartDirSouth) {
          stop_tile = 0xB7;
        } else if (open_dirs & kMinecartDirNorth) {
          stop_tile = 0xB8;
        } else {
          stop_tile = 0xB9;
        }
      }
      out.push_back(MinecartDockCandidate{
          .tile_x = x,
          .tile_y = y,
          .inferred_stop_tile = stop_tile,
          .current_dock = is_cur,
      });
    }
  }
  return out;
}

absl::StatusOr<RailStrokePlan> PlanRailCenterlineStroke(
    const Room& room, std::span<const std::pair<int, int>> centerline_tiles,
    RailStrokeStyle style, RailCrossingPolicy crossing_policy,
    bool cap_endpoints) {
  if (centerline_tiles.empty()) {
    return absl::InvalidArgumentError("Centerline stroke is empty");
  }

  // Expand consecutive orthogonal segments into 2-tile (16px) stepped cells.
  std::vector<std::pair<int, int>> path;
  for (size_t i = 0; i < centerline_tiles.size(); ++i) {
    int x = centerline_tiles[i].first & ~1;
    int y = centerline_tiles[i].second & ~1;
    if (!IsValidAlignedTile(x, y)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Centerline point (%d,%d) out of room bounds", x, y));
    }
    if (path.empty()) {
      path.emplace_back(x, y);
      continue;
    }
    const auto [px, py] = path.back();
    if (px == x && py == y) {
      continue;
    }
    if (px != x && py != y) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Centerline segment (%d,%d)->(%d,%d) must be orthogonal", px, py, x,
          y));
    }
    int cx = px;
    int cy = py;
    const int step_x = (x > px) ? 2 : (x < px ? -2 : 0);
    const int step_y = (y > py) ? 2 : (y < py ? -2 : 0);
    while (cx != x || cy != y) {
      cx += step_x;
      cy += step_y;
      if (path.back().first != cx || path.back().second != cy) {
        path.emplace_back(cx, cy);
      }
    }
  }

  std::map<std::pair<int, int>, uint8_t> stroke_ports;
  std::set<std::pair<int, int>> footprint;
  for (size_t i = 0; i < path.size(); ++i) {
    footprint.insert(path[i]);
    uint8_t ports = 0;
    if (i > 0) {
      ports |= CardinalStepDir(path[i].first, path[i].second, path[i - 1].first,
                               path[i - 1].second);
    }
    if (i + 1 < path.size()) {
      ports |= CardinalStepDir(path[i].first, path[i].second, path[i + 1].first,
                               path[i + 1].second);
    }
    if (ports == 0) {
      ports = kMinecartDirWest | kMinecartDirEast;
    } else if (ports == kMinecartDirNorth || ports == kMinecartDirSouth) {
      ports = kMinecartDirNorth | kMinecartDirSouth;
    } else if (ports == kMinecartDirWest || ports == kMinecartDirEast) {
      ports = kMinecartDirWest | kMinecartDirEast;
    }
    stroke_ports[path[i]] |= ports;
  }

  // Inspect existing floor-0/floor-1 visual rail ports and overrides.
  const auto existing_objects = room.GetTileObjects();
  const CustomCollisionMap& existing_col = room.custom_collision();
  std::map<std::pair<int, int>, uint8_t> existing_floor0_ports;

  for (const auto& obj : existing_objects) {
    const int floor = (obj.GetLayerValue() == 1) ? 1 : 0;
    if (floor != 0) {
      continue;
    }
    const uint8_t col_tile = VisualObjectColTile(obj);
    if (col_tile == 0) {
      continue;
    }
    const uint8_t ports = MinecartCollisionTileDirMask(col_tile);
    if (IsResizableHorizontalMinecartTrack(obj.id_)) {
      const int blocks = (obj.size_ & 0x0F) + 1;
      for (int b = 0; b < blocks; ++b) {
        const int bx = obj.x_ + b * 2;
        if (bx <= 62) {
          existing_floor0_ports[{bx, obj.y_}] |= ports;
        }
      }
    } else if (IsResizableVerticalMinecartTrack(obj.id_)) {
      const int blocks = (obj.size_ & 0x0F) + 1;
      for (int b = 0; b < blocks; ++b) {
        const int by = obj.y_ + b * 2;
        if (by <= 62) {
          existing_floor0_ports[{obj.x_, by}] |= ports;
        }
      }
    } else {
      existing_floor0_ports[{obj.x_, obj.y_}] |= ports;
    }
  }
  for (const auto& [cell, _] : stroke_ports) {
    const int idx = cell.second * 64 + cell.first;
    if (existing_col.HasOverride(idx)) {
      const uint8_t col_ports =
          MinecartCollisionTileDirMask(existing_col.tiles[idx]);
      if (col_ports != 0) {
        existing_floor0_ports[cell] = col_ports;
      }
    }
  }

  RailStrokePlan plan;
  plan.room_id = room.id();
  plan.collision_after = existing_col;
  plan.touched_cells.assign(footprint.begin(), footprint.end());

  const uint8_t target_layer =
      (crossing_policy == RailCrossingPolicy::kSeparateFloor) ? 1 : 0;

  // Detect ambiguous crossings against existing floor-0 rails.
  if (target_layer == 0) {
    for (const auto& [cell, sp] : stroke_ports) {
      auto it = existing_floor0_ports.find(cell);
      if (it == existing_floor0_ports.end()) {
        continue;
      }
      const uint8_t ep = it->second;
      const bool extra_ports = (ep & ~sp) != 0;
      const bool has_special =
          CellHasCustomStopOrSwitch(existing_col, cell.first, cell.second);
      if ((extra_ports || has_special) &&
          crossing_policy == RailCrossingPolicy::kAskAmbiguous) {
        plan.ambiguous_crossings.push_back(cell);
      }
    }
    if (!plan.ambiguous_crossings.empty()) {
      plan.objects_after = existing_objects;
      return plan;
    }
  }

  // Filter / split existing rail objects only on `target_layer` inside the
  // stroke footprint; all unrelated objects and non-stroke cells stay intact.
  for (const auto& obj : existing_objects) {
    const int obj_floor = (obj.GetLayerValue() == 1) ? 1 : 0;
    const uint8_t col_tile = VisualObjectColTile(obj);
    if (col_tile == 0 || obj_floor != target_layer) {
      plan.objects_after.push_back(obj);
      continue;
    }
    if (IsResizableHorizontalMinecartTrack(obj.id_)) {
      const int blocks = (obj.size_ & 0x0F) + 1;
      int run_start = -1;
      for (int b = 0; b <= blocks; ++b) {
        const int bx = obj.x_ + b * 2;
        const bool keep =
            (b < blocks) && !CellInFootprint(footprint, bx, obj.y_);
        if (keep && run_start < 0) {
          run_start = bx;
        } else if (!keep && run_start >= 0) {
          const int count = (bx - run_start) / 2;
          plan.objects_after.emplace_back(obj.id_, run_start, obj.y_, count - 1,
                                          obj.GetLayerValue());
          run_start = -1;
        }
      }
      continue;
    }
    if (IsResizableVerticalMinecartTrack(obj.id_)) {
      const int blocks = (obj.size_ & 0x0F) + 1;
      int run_start = -1;
      for (int b = 0; b <= blocks; ++b) {
        const int by = obj.y_ + b * 2;
        const bool keep =
            (b < blocks) && !CellInFootprint(footprint, obj.x_, by);
        if (keep && run_start < 0) {
          run_start = by;
        } else if (!keep && run_start >= 0) {
          const int count = (by - run_start) / 2;
          plan.objects_after.emplace_back(obj.id_, obj.x_, run_start, count - 1,
                                          obj.GetLayerValue());
          run_start = -1;
        }
      }
      continue;
    }
    if (CellInFootprint(footprint, obj.x_, obj.y_)) {
      continue;
    }
    plan.objects_after.push_back(obj);
  }

  // Compute merged ports per footprint cell and batch straight runs into
  // resizable $57-$5A objects; emit corners/junctions/crossings as $31/$32 +
  // collision.
  std::vector<std::pair<std::pair<int, int>, uint8_t>> cells(
      stroke_ports.begin(), stroke_ports.end());
  std::set<std::pair<int, int>> emitted_straight;

  auto final_ports_at = [&](const std::pair<int, int>& cell) -> uint8_t {
    uint8_t ports = stroke_ports[cell];
    if (target_layer == 0 && crossing_policy == RailCrossingPolicy::kJunction) {
      auto it = existing_floor0_ports.find(cell);
      if (it != existing_floor0_ports.end()) {
        ports |= it->second;
      }
    }
    return ports;
  };

  const int h_id = (style == RailStrokeStyle::kPit) ? 0x57 : 0x59;
  const int v_id = (style == RailStrokeStyle::kPit) ? 0x58 : 0x5A;

  for (const auto& [cell, _] : cells) {
    const uint8_t ports = final_ports_at(cell);
    uint8_t col_tile = 0;
    auto visual = VisualForPorts(ports, style, &col_tile);
    if (!visual) {
      continue;
    }
    if (target_layer == 0 &&
        existing_col.HasOverride(cell.second * 64 + cell.first)) {
      const uint8_t prev = existing_col.tiles[cell.second * 64 + cell.first];
      // Preserve explicit switches/stops unless the cell changed topology.
      if ((prev >= 0xD0 && prev <= 0xD3) ||
          (IsValidStopTile(prev) && !cap_endpoints)) {
        plan.warnings.push_back(absl::StrFormat(
            "Preserved custom switch/stop override 0x%02X at (%d,%d)", prev,
            cell.first, cell.second));
      } else if (col_tile != 0) {
        plan.collision_after.SetOverride(cell.second * 64 + cell.first,
                                         col_tile);
      } else {
        plan.collision_after.ClearOverride(cell.second * 64 + cell.first);
      }
    } else if (target_layer == 0 && col_tile != 0) {
      plan.collision_after.SetOverride(cell.second * 64 + cell.first, col_tile);
    }

    if (ports == (kMinecartDirWest | kMinecartDirEast)) {
      if (emitted_straight.count(cell)) {
        continue;
      }
      int end_x = cell.first;
      while (emitted_straight.size() < 4096) {
        std::pair<int, int> next_c{end_x + 2, cell.second};
        if (stroke_ports.find(next_c) == stroke_ports.end() ||
            final_ports_at(next_c) != (kMinecartDirWest | kMinecartDirEast) ||
            (end_x - cell.first) / 2 + 1 >= 16) {
          break;
        }
        end_x += 2;
      }
      const int blocks = (end_x - cell.first) / 2 + 1;
      for (int b = 0; b < blocks; ++b) {
        emitted_straight.insert({cell.first + b * 2, cell.second});
      }
      plan.objects_after.emplace_back(h_id, cell.first, cell.second, blocks - 1,
                                      target_layer);
    } else if (ports == (kMinecartDirNorth | kMinecartDirSouth)) {
      if (emitted_straight.count(cell)) {
        continue;
      }
      int end_y = cell.second;
      while (emitted_straight.size() < 4096) {
        std::pair<int, int> next_c{cell.first, end_y + 2};
        if (stroke_ports.find(next_c) == stroke_ports.end() ||
            final_ports_at(next_c) != (kMinecartDirNorth | kMinecartDirSouth) ||
            (end_y - cell.second) / 2 + 1 >= 16) {
          break;
        }
        end_y += 2;
      }
      const int blocks = (end_y - cell.second) / 2 + 1;
      for (int b = 0; b < blocks; ++b) {
        emitted_straight.insert({cell.first, cell.second + b * 2});
      }
      plan.objects_after.emplace_back(v_id, cell.first, cell.second, blocks - 1,
                                      target_layer);
    } else {
      plan.objects_after.emplace_back(visual->first, cell.first, cell.second,
                                      visual->second, target_layer);
    }
  }

  if (cap_endpoints && target_layer == 0 && path.size() >= 2) {
    const auto stamp_cap = [&](const std::pair<int, int>& end_pt,
                               const std::pair<int, int>& inner_pt) {
      const uint8_t to_inner = CardinalStepDir(end_pt.first, end_pt.second,
                                               inner_pt.first, inner_pt.second);
      const uint8_t stop = StopTileForDeparture(to_inner);
      if (stop != 0) {
        plan.collision_after.SetOverride(end_pt.second * 64 + end_pt.first,
                                         stop);
      }
    };
    stamp_cap(path.front(), path[1]);
    stamp_cap(path.back(), path[path.size() - 2]);
  }

  return plan;
}

SwitchChannelChangePreview PreviewSwitchChannelChange(
    const MinecartNetworkModel& network, int room_id, int tile_x, int tile_y,
    int new_channel) {
  SwitchChannelChangePreview preview;
  preview.new_channel = new_channel;
  const int ax = tile_x & ~1;
  const int ay = tile_y & ~1;
  if (const auto* r = network.FindRoom(room_id)) {
    for (const auto& l : r->levers) {
      if (l.tile_x == ax && l.tile_y == ay) {
        preview.old_channel = l.channel;
        break;
      }
    }
    for (const auto& sw : r->switch_tracks) {
      if (sw.tile_x == ax && sw.tile_y == ay) {
        preview.old_channel = sw.channel;
        break;
      }
    }
  }
  std::set<int> rooms;
  if (const auto* old_ch = network.FindChannel(preview.old_channel)) {
    preview.levers_in_old_channel = static_cast<int>(old_ch->levers.size());
    preview.tracks_in_old_channel = static_cast<int>(old_ch->tracks.size());
    rooms.insert(old_ch->affected_rooms.begin(), old_ch->affected_rooms.end());
  }
  if (const auto* new_ch = network.FindChannel(new_channel)) {
    preview.levers_in_new_channel = static_cast<int>(new_ch->levers.size());
    preview.tracks_in_new_channel = static_cast<int>(new_ch->tracks.size());
    rooms.insert(new_ch->affected_rooms.begin(), new_ch->affected_rooms.end());
  }
  rooms.insert(room_id);
  preview.affected_rooms.assign(rooms.begin(), rooms.end());

  if (preview.levers_in_old_channel > 1 || preview.tracks_in_old_channel > 1) {
    preview.warnings.push_back(absl::StrFormat(
        "Channel %d currently links %d lever(s) and %d track(s) across %zu "
        "room(s)",
        preview.old_channel, preview.levers_in_old_channel,
        preview.tracks_in_old_channel, rooms.size()));
  }
  return preview;
}

absl::StatusOr<std::vector<Sprite>> PlanSetSpriteSwitchChannel(
    const Room& room, size_t sprite_index, int new_channel) {
  if (new_channel < 0 || new_channel >= kMinecartTrackSlotCount) {
    return absl::InvalidArgumentError("Switch channel must be in 0..31");
  }
  auto sprites = room.GetSprites();
  if (sprite_index >= sprites.size() || sprites[sprite_index].deleted()) {
    return absl::NotFoundError("Selected sprite is missing or deleted");
  }
  auto& target = sprites[sprite_index];
  if (target.id() != kMinecartLeverSpriteId &&
      target.id() != kMinecartSwitchTrackSpriteId) {
    return absl::InvalidArgumentError(
        "Sprite must be a switch lever ($AF) or switch track ($B0)");
  }
  if (MinecartRoomSwitchChannel(room.id(), target.id(), target.subtype()) < 0) {
    return absl::FailedPreconditionError(
        "This sprite does not use a switch channel.");
  }
  int encoded = new_channel;
  if (target.id() == kMinecartLeverSpriteId &&
      IsMinecartFormLever(target.subtype())) {
    if (new_channel > 6) {
      return absl::InvalidArgumentError(
          "Hammer stakes and Goron bumpers use channels 0 through 6.");
    }
    encoded |= target.subtype() & 0x18;
  }
  if (MinecartRoomSwitchChannel(room.id(), target.id(), encoded) !=
      new_channel) {
    return absl::InvalidArgumentError(
        "This channel would change the sprite's job. Choose another channel.");
  }
  if (target.id() == kMinecartLeverSpriteId) {
    for (size_t i = 0; i < sprites.size(); ++i) {
      if (i == sprite_index || sprites[i].deleted()) {
        continue;
      }
      if (sprites[i].id() == kMinecartLeverSpriteId &&
          MinecartRoomSwitchChannel(room.id(), sprites[i].id(),
                                    sprites[i].subtype()) == new_channel) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Room 0x%03X already has a $AF lever for channel %d", room.id(),
            new_channel));
      }
    }
  }
  target.set_subtype(encoded);
  return sprites;
}

namespace {

constexpr int kTrackGrid = 64;

bool IsSettableTrackBehavior(uint8_t value) {
  return (value >= 0xB0 && value <= 0xB6) || (value >= 0xBB && value <= 0xBE) ||
         (value >= 0xD0 && value <= 0xD3);
}

std::string FormatPorts(uint8_t ports) {
  std::string out;
  for (uint8_t dir : {kMinecartDirNorth, kMinecartDirSouth, kMinecartDirWest,
                      kMinecartDirEast}) {
    if ((ports & dir) == 0) {
      continue;
    }
    if (!out.empty()) {
      out += ",";
    }
    out += MinecartDirName(dir);
  }
  return out.empty() ? "none" : out;
}

// Ports drawn by track objects at each collision cell. Matches the footprints
// the minecart audit uses: 2x2 for 0x31/0x32, a run of 2x2 for 0x57-0x5A.
std::array<uint8_t, kTrackGrid * kTrackGrid> DrawnTrackPorts(
    const std::vector<RoomObject>& objects) {
  std::array<uint8_t, kTrackGrid * kTrackGrid> ports{};
  for (const auto& obj : objects) {
    const int subtype = obj.size_ & 0x1F;
    if (!IsMinecartTrackVisualObject(obj.id_, subtype)) {
      continue;
    }
    int w = 2;
    int h = 2;
    if (IsResizableMinecartTrackObject(obj.id_)) {
      const int span = ((obj.size_ & 0x0F) + 1) * 2;
      (IsResizableHorizontalMinecartTrack(obj.id_) ? w : h) = span;
    }
    const uint8_t mask = MinecartTrackVisualDirMask(obj.id_, subtype);
    for (int dy = 0; dy < h; ++dy) {
      for (int dx = 0; dx < w; ++dx) {
        const int gx = obj.x_ + dx;
        const int gy = obj.y_ + dy;
        if (gx >= 0 && gx < kTrackGrid && gy >= 0 && gy < kTrackGrid) {
          ports[static_cast<size_t>(gy * kTrackGrid + gx)] |= mask;
        }
      }
    }
  }
  return ports;
}

}  // namespace

uint8_t MinecartSwitchForCorner(uint8_t corner_tile) {
  switch (corner_tile) {
    case 0xB2:
      return 0xD0;
    case 0xB3:
      return 0xD1;
    case 0xB4:
      return 0xD2;
    case 0xB5:
      return 0xD3;
    default:
      return 0;
  }
}

absl::StatusOr<TrackCellEditPlan> PlanSetTrackCell(const Room& room, int tile_x,
                                                   int tile_y,
                                                   uint8_t new_value) {
  if (tile_x < 0 || tile_x >= kTrackGrid || tile_y < 0 ||
      tile_y >= kTrackGrid) {
    return absl::OutOfRangeError(
        absl::StrFormat("Cell (%d,%d) is outside the 64x64 room collision grid",
                        tile_x, tile_y));
  }
  if (!IsSettableTrackBehavior(new_value)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "0x%02X is not a settable rail behavior; use $B0-$B6, $BB-$BE or "
        "$D0-$D3 (stops $B7-$BA belong to dungeon-minecart-attach-dock)",
        new_value));
  }

  const CustomCollisionMap& before = room.custom_collision();
  const size_t offset = static_cast<size_t>(tile_y * kTrackGrid + tile_x);
  const auto drawn = DrawnTrackPorts(room.GetTileObjects());

  TrackCellEditPlan plan;
  plan.room_id = room.id();
  plan.tile_x = tile_x;
  plan.tile_y = tile_y;
  plan.old_override = before.HasOverride(offset);
  plan.old_value = plan.old_override ? before.tiles[offset] : 0;
  plan.new_value = new_value;
  plan.drawn_ports = drawn[offset];
  plan.required_ports = MinecartCollisionTileDirMask(new_value);

  if (plan.old_override) {
    if (plan.old_value >= 0xB7 && plan.old_value <= 0xBA) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Cell (%d,%d) holds stop 0x%02X; stops are protected (move docks "
          "with dungeon-minecart-attach-dock)",
          tile_x, tile_y, plan.old_value));
    }
    if (!IsSettableTrackBehavior(plan.old_value)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Cell (%d,%d) holds non-rail collision 0x%02X; refusing to replace "
          "it with rail behavior",
          tile_x, tile_y, plan.old_value));
    }
  } else if (plan.drawn_ports == kMinecartDirNone) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cell (%d,%d) is not a rail cell: no drawn track object and no rail "
        "collision override",
        tile_x, tile_y));
  }

  plan.changed = !plan.old_override || plan.old_value != new_value;
  plan.collision_after = before;
  plan.collision_after.SetOverride(offset, new_value);

  // A leg is connected when the adjacent rail (one or two cells out, since
  // track pieces are 16px) accepts travel back toward this cell.
  for (uint8_t dir : {kMinecartDirNorth, kMinecartDirSouth, kMinecartDirWest,
                      kMinecartDirEast}) {
    if ((plan.required_ports & dir) == 0) {
      continue;
    }
    const int dx = dir == kMinecartDirEast   ? 1
                   : dir == kMinecartDirWest ? -1
                                             : 0;
    const int dy = dir == kMinecartDirSouth   ? 1
                   : dir == kMinecartDirNorth ? -1
                                              : 0;
    const uint8_t back = OppositeMinecartDir(dir);
    for (int step = 1; step <= 2; ++step) {
      const int nx = tile_x + dx * step;
      const int ny = tile_y + dy * step;
      if (nx < 0 || nx >= kTrackGrid || ny < 0 || ny >= kTrackGrid) {
        break;
      }
      const size_t n = static_cast<size_t>(ny * kTrackGrid + nx);
      uint8_t ports = drawn[n];
      if (before.HasOverride(n)) {
        ports |= MinecartCollisionTileDirMask(before.tiles[n]);
      }
      if ((ports & back) != 0) {
        plan.connected_ports |= dir;
        break;
      }
    }
  }

  const uint8_t undrawn = plan.required_ports & ~plan.drawn_ports;
  if (plan.drawn_ports == kMinecartDirNone) {
    plan.warnings.push_back(absl::StrFormat(
        "No drawn track object covers (%d,%d); the rail exists only in custom "
        "collision",
        tile_x, tile_y));
  } else if (undrawn != 0) {
    plan.warnings.push_back(absl::StrFormat(
        "Drawn track at (%d,%d) shows %s but 0x%02X needs %s; draw the %s leg "
        "(dungeon-minecart-draw-rail --crossing junction) so graphics match "
        "behavior",
        tile_x, tile_y, FormatPorts(plan.drawn_ports), new_value,
        FormatPorts(plan.required_ports), FormatPorts(undrawn)));
  }
  const uint8_t unconnected = plan.required_ports & ~plan.connected_ports;
  if (unconnected != 0) {
    plan.warnings.push_back(
        absl::StrFormat("No neighboring rail accepts the %s leg of (%d,%d)",
                        FormatPorts(unconnected), tile_x, tile_y));
  }

  if (new_value >= 0xD0 && new_value <= 0xD3) {
    for (const auto& sprite : room.GetSprites()) {
      if (!sprite.deleted() && sprite.id() == kMinecartSwitchTrackSpriteId &&
          sprite.x() * 2 == tile_x && sprite.y() * 2 == tile_y) {
        plan.switch_track_sprite = true;
        break;
      }
    }
    if ((tile_x & 1) != 0 || (tile_y & 1) != 0) {
      plan.warnings.push_back(absl::StrFormat(
          "Switch cell (%d,%d) is not 16px aligned; the cart only matches a "
          "$B0 SwitchTrack sprite on even cells",
          tile_x, tile_y));
    } else if (!plan.switch_track_sprite) {
      plan.warnings.push_back(absl::StrFormat(
          "No $B0 SwitchTrack sprite at sprite cell (%d,%d); without it the "
          "cart keeps its heading over the cell (place one, then "
          "dungeon-minecart-link-switch)",
          tile_x / 2, tile_y / 2));
    }
  }
  return plan;
}

}  // namespace yaze::zelda3
