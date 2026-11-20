#include "zelda3/overworld/overworld_collision_audit.h"

#include <algorithm>
#include <array>
#include <optional>
#include <span>

#include "absl/strings/str_format.h"
#include "rom/lyra_layout_descriptor.h"
#include "rom/rom.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

constexpr int kTilesPerAxis = 32;
constexpr int kMapsPerWorld = 0x40;
constexpr int kGridCols = 8;

bool ResolveTileTypesForMap(const Overworld& overworld, int map_id,
                            std::array<uint8_t, kNumTileTypes>* out) {
  if (auto resolved = overworld.GetTile8CollisionTypes(map_id); resolved.ok()) {
    *out = *resolved;
    return true;
  }
  if (overworld.rom() == nullptr || !overworld.rom()->is_loaded()) {
    *out = overworld.all_tiles_types();
    return true;
  }
  return false;
}

bool ResolveTile16ForMap(const Overworld& overworld, int map_id,
                         uint16_t tile16_id, gfx::Tile16* out) {
  if (auto override_tile =
          overworld.FindPageTile16Definition(map_id, tile16_id);
      override_tile.has_value()) {
    *out = *override_tile;
    return true;
  }
  if (tile16_id < overworld.tiles16().size()) {
    *out = overworld.tiles16()[tile16_id];
    return true;
  }
  return false;
}

const OverworldBlockset& WorldBlockset(const OverworldMapTiles& tiles,
                                       int world) {
  if (world == 0) {
    return tiles.light_world;
  }
  if (world == 1) {
    return tiles.dark_world;
  }
  return tiles.special_world;
}

// Evaluates a single cell on `map_id` at local Tile16 coords (local_tx, local_ty).
bool EvaluateCell(const Overworld& overworld, const OverworldBlockset& blockset,
                  int map_id, int local_tx, int local_ty,
                  const std::array<uint8_t, kNumTileTypes>& tile_types,
                  const std::set<uint16_t>& record413_ids,
                  OverworldTileCollisionCell* out) {
  const int local_index = map_id % kMapsPerWorld;
  const int map_col = local_index % kGridCols;
  const int map_row = local_index / kGridCols;
  const int wx = map_col * kTilesPerAxis + local_tx;
  const int wy = map_row * kTilesPerAxis + local_ty;

  if (wx < 0 || wy < 0 || wx >= static_cast<int>(blockset.size()) ||
      wy >= static_cast<int>(blockset[wx].size())) {
    return false;
  }

  const uint16_t tile16_id = blockset[wx][wy];
  out->tile16_id = tile16_id;
  out->has_semantic_override = record413_ids.contains(tile16_id);

  gfx::Tile16 def;
  if (!ResolveTile16ForMap(overworld, map_id, tile16_id, &def)) {
    out->quad_tile_types.fill(0xFF);
    out->quad_categories.fill(OverworldCollisionCategory::kUnknown);
    return true;
  }

  const std::array<uint16_t, 4> qids = {def.tile0_.id_, def.tile1_.id_,
                                        def.tile2_.id_, def.tile3_.id_};
  for (size_t q = 0; q < 4; ++q) {
    const uint8_t tt = tile_types[qids[q] & 0x1FFu];
    out->quad_tile_types[q] = tt;
    out->quad_categories[q] = ClassifyOverworldTileType(tt);
  }
  return true;
}

OverworldCollisionCategory DominantEdgeCategory(OverworldCollisionCategory a,
                                                OverworldCollisionCategory b) {
  if (IsPassableCollisionCategory(a) || IsPassableCollisionCategory(b)) {
    if (a == OverworldCollisionCategory::kStairs ||
        b == OverworldCollisionCategory::kStairs) {
      return OverworldCollisionCategory::kStairs;
    }
    if (a == OverworldCollisionCategory::kWalkable ||
        b == OverworldCollisionCategory::kWalkable) {
      return OverworldCollisionCategory::kWalkable;
    }
    if (IsPassableCollisionCategory(a)) {
      return a;
    }
    return b;
  }
  return a;
}

bool IsWaterCategory(OverworldCollisionCategory c) {
  return c == OverworldCollisionCategory::kShallowWater ||
         c == OverworldCollisionCategory::kDeepWater ||
         c == OverworldCollisionCategory::kRoughWater;
}

bool IsHardBlockedCategory(OverworldCollisionCategory c) {
  return c == OverworldCollisionCategory::kSolid ||
         c == OverworldCollisionCategory::kPit;
}

bool IsTileBlockedForEndpoint(const OverworldTileCollisionCell& cell,
                              bool is_hole) {
  if (is_hole) {
    // Holes/pits intentionally sit on pit or interactive tiles.
    return false;
  }
  int passable = 0;
  int interactive = 0;
  int hard_blocked = 0;
  for (auto cat : cell.quad_categories) {
    if (cat == OverworldCollisionCategory::kWalkable ||
        cat == OverworldCollisionCategory::kStairs ||
        cat == OverworldCollisionCategory::kShallowWater) {
      ++passable;
    } else if (cat == OverworldCollisionCategory::kInteractive) {
      ++interactive;
    } else if (IsHardBlockedCategory(cat) ||
               cat == OverworldCollisionCategory::kDeepWater ||
               cat == OverworldCollisionCategory::kRoughWater ||
               cat == OverworldCollisionCategory::kLedge) {
      ++hard_blocked;
    }
  }
  if (interactive > 0 || passable >= 2) {
    return false;
  }
  return hard_blocked >= 3 || (passable == 0 && interactive == 0);
}

}  // namespace

OverworldCollisionCategory ClassifyOverworldTileType(uint8_t tt) {
  if (tt == 0x22) {
    return OverworldCollisionCategory::kStairs;
  }
  if (tt >= 0x6C && tt <= 0x6F) {
    return OverworldCollisionCategory::kRoughWater;
  }
  switch (tt) {
    case 0x08:
    case 0x4B:
    case 0x80:
      return OverworldCollisionCategory::kDeepWater;
    case 0x09:
      return OverworldCollisionCategory::kShallowWater;
    case 0x20:
      return OverworldCollisionCategory::kPit;
    case 0x28:
    case 0x29:
    case 0x2A:
    case 0x2B:
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
      return OverworldCollisionCategory::kLedge;
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57:
      return OverworldCollisionCategory::kInteractive;
    case 0x00:
    case 0x05:
    case 0x06:
    case 0x07:
    case 0x0E:
    case 0x0F:
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17:
    case 0x21:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x40:
    case 0x46:
    case 0x48:
    case 0x4A:
    case 0x4F:
    case 0x64:
    case 0x65:
      return OverworldCollisionCategory::kWalkable;
    default:
      if (tt >= 0x30 && tt <= 0x3F) {
        return OverworldCollisionCategory::kWalkable;
      }
      return OverworldCollisionCategory::kSolid;
  }
}

const char* OverworldCollisionCategoryName(OverworldCollisionCategory cat) {
  switch (cat) {
    case OverworldCollisionCategory::kWalkable:
      return "Walkable";
    case OverworldCollisionCategory::kStairs:
      return "Stairs ($22)";
    case OverworldCollisionCategory::kShallowWater:
      return "Shallow Water";
    case OverworldCollisionCategory::kDeepWater:
      return "Deep Water";
    case OverworldCollisionCategory::kRoughWater:
      return "Rough Water ($6C-$6F)";
    case OverworldCollisionCategory::kLedge:
      return "Ledge";
    case OverworldCollisionCategory::kPit:
      return "Pit";
    case OverworldCollisionCategory::kInteractive:
      return "Interactive";
    case OverworldCollisionCategory::kSolid:
      return "Solid";
    case OverworldCollisionCategory::kUnknown:
    default:
      return "Unknown";
  }
}

const char* OverworldSeamDirectionName(OverworldSeamDirection dir) {
  switch (dir) {
    case OverworldSeamDirection::kNorth:
      return "North";
    case OverworldSeamDirection::kSouth:
      return "South";
    case OverworldSeamDirection::kWest:
      return "West";
    case OverworldSeamDirection::kEast:
      return "East";
  }
  return "?";
}

bool IsPassableCollisionCategory(OverworldCollisionCategory cat) {
  return cat == OverworldCollisionCategory::kWalkable ||
         cat == OverworldCollisionCategory::kStairs ||
         cat == OverworldCollisionCategory::kShallowWater ||
         cat == OverworldCollisionCategory::kDeepWater ||
         cat == OverworldCollisionCategory::kRoughWater ||
         cat == OverworldCollisionCategory::kInteractive;
}

std::set<uint16_t> CollectRecord413TileIdsForMap(const Overworld& overworld,
                                                 const Rom* rom, int map_id) {
  std::set<uint16_t> ids;
  if (map_id < 0 || map_id >= kExpandedMapCount) {
    return ids;
  }

  for (const auto& row : overworld.page_tile16()) {
    if (row.map_id == map_id) {
      ids.insert(row.tile_id);
    }
  }
  if (!ids.empty() || !overworld.page_tile16().empty()) {
    return ids;
  }

  // Fallback: inspect raw OOSOW192 descriptor entry 413 directly from ROM.
  const Rom* source_rom =
      (rom != nullptr && rom->is_loaded()) ? rom : overworld.rom();
  if (source_rom == nullptr || !source_rom->is_loaded()) {
    return ids;
  }
  const auto& bytes = source_rom->vector();
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  if (layout.presence != rom::LyraLayoutPresence::kValid) {
    return ids;
  }
  for (const auto& entry : layout.entries) {
    if (entry.id != rom::kNativePageTile16TableId) {
      continue;
    }
    const size_t total =
        static_cast<size_t>(entry.count) * static_cast<size_t>(entry.stride);
    if (entry.pc_address <= bytes.size() &&
        total <= bytes.size() - entry.pc_address) {
      auto decoded = rom::DecodeNativePageTile16(
          std::span<const uint8_t>(bytes.data() + entry.pc_address, total),
          layout.capacity);
      if (decoded.ok()) {
        for (const auto& row : *decoded) {
          if (row.map_id == map_id) {
            ids.insert(row.tile_id);
          }
        }
      }
    }
    break;
  }
  return ids;
}

OverworldMapCollisionAudit AuditOverworldMapCollision(
    const Overworld& overworld, const Rom* rom, int map_id) {
  OverworldMapCollisionAudit report;
  report.map_id = map_id;

  const int max_maps = overworld.is_loaded() ? overworld.inspected_map_count()
                                             : kExpandedMapCount;
  if (map_id < 0 || map_id >= max_maps) {
    report.error =
        absl::StrFormat("Map $%02X is out of range (max %d)", map_id, max_maps);
    return report;
  }

  std::array<uint8_t, kNumTileTypes> tile_types{};
  if (!ResolveTileTypesForMap(overworld, map_id, &tile_types)) {
    report.error = absl::StrFormat(
        "Tile8 collision table unavailable for map $%02X", map_id);
    return report;
  }

  const int world = map_id / kMapsPerWorld;
  const int local_index = map_id % kMapsPerWorld;
  const int map_col = local_index % kGridCols;
  const int map_row = local_index / kGridCols;

  const OverworldMapTiles tiles = overworld.map_tiles();
  const OverworldBlockset& blockset = WorldBlockset(tiles, world);
  const std::set<uint16_t> record413_ids =
      CollectRecord413TileIdsForMap(overworld, rom, map_id);
  report.record413_entries_on_map = static_cast<int>(record413_ids.size());

  for (int ty = 0; ty < kTilesPerAxis; ++ty) {
    for (int tx = 0; tx < kTilesPerAxis; ++tx) {
      auto& cell = report.cells[static_cast<size_t>(ty * kTilesPerAxis + tx)];
      if (!EvaluateCell(overworld, blockset, map_id, tx, ty, tile_types,
                        record413_ids, &cell)) {
        report.error = absl::StrFormat(
            "Map tile grid unavailable for map $%02X at (%d, %d)", map_id, tx,
            ty);
        return report;
      }

      if (cell.has_semantic_override) {
        ++report.semantic_override_tiles;
      }
      bool has_stairs = false;
      bool has_water = false;
      bool has_walkable = false;
      int solid_quads = 0;
      for (auto c : cell.quad_categories) {
        if (c == OverworldCollisionCategory::kStairs) {
          has_stairs = true;
        } else if (IsWaterCategory(c)) {
          has_water = true;
        } else if (c == OverworldCollisionCategory::kWalkable ||
                   c == OverworldCollisionCategory::kInteractive) {
          has_walkable = true;
        } else if (IsHardBlockedCategory(c)) {
          ++solid_quads;
        }
      }
      if (has_stairs) {
        ++report.stairs_tiles;
      } else if (has_water && !has_walkable) {
        ++report.water_tiles;
      } else if (solid_quads == 4) {
        ++report.solid_tiles;
      } else if (has_walkable) {
        ++report.walkable_tiles;
      }
    }
  }

  // 4-edge neighbor seam audit within the same 64-map world.
  struct EdgeSpec {
    OverworldSeamDirection dir;
    int dcol;
    int drow;
  };
  constexpr std::array<EdgeSpec, 4> kEdges = {{
      {OverworldSeamDirection::kNorth, 0, -1},
      {OverworldSeamDirection::kSouth, 0, 1},
      {OverworldSeamDirection::kWest, -1, 0},
      {OverworldSeamDirection::kEast, 1, 0},
  }};

  for (const auto& edge : kEdges) {
    const int ncol = map_col + edge.dcol;
    const int nrow = map_row + edge.drow;
    if (ncol < 0 || ncol >= kGridCols || nrow < 0 || nrow >= kGridCols) {
      continue;
    }
    const int neighbor_id = world * kMapsPerWorld + nrow * kGridCols + ncol;
    if (neighbor_id < 0 || neighbor_id >= max_maps) {
      continue;
    }
    // Skip neighbor seams if the neighbor map isn't present in the loaded model.
    if (overworld.is_loaded() &&
        overworld.overworld_map(neighbor_id) == nullptr) {
      continue;
    }

    std::array<uint8_t, kNumTileTypes> neighbor_tt{};
    if (!ResolveTileTypesForMap(overworld, neighbor_id, &neighbor_tt)) {
      continue;
    }
    const std::set<uint16_t> neighbor_r413 =
        CollectRecord413TileIdsForMap(overworld, rom, neighbor_id);

    for (int i = 0; i < kTilesPerAxis; ++i) {
      int lx = 0, ly = 0, nx = 0, ny = 0;
      size_t lq0 = 0, lq1 = 0, nq0 = 0, nq1 = 0;
      switch (edge.dir) {
        case OverworldSeamDirection::kNorth:
          lx = i;
          ly = 0;
          nx = i;
          ny = kTilesPerAxis - 1;
          lq0 = 0;
          lq1 = 1;  // TL, TR
          nq0 = 2;
          nq1 = 3;  // BL, BR
          break;
        case OverworldSeamDirection::kSouth:
          lx = i;
          ly = kTilesPerAxis - 1;
          nx = i;
          ny = 0;
          lq0 = 2;
          lq1 = 3;
          nq0 = 0;
          nq1 = 1;
          break;
        case OverworldSeamDirection::kWest:
          lx = 0;
          ly = i;
          nx = kTilesPerAxis - 1;
          ny = i;
          lq0 = 0;
          lq1 = 2;  // TL, BL
          nq0 = 1;
          nq1 = 3;  // TR, BR
          break;
        case OverworldSeamDirection::kEast:
          lx = kTilesPerAxis - 1;
          ly = i;
          nx = 0;
          ny = i;
          lq0 = 1;
          lq1 = 3;
          nq0 = 0;
          nq1 = 2;
          break;
      }

      const auto& lcell = report.Cell(lx, ly);
      OverworldTileCollisionCell ncell;
      if (!EvaluateCell(overworld, blockset, neighbor_id, nx, ny, neighbor_tt,
                        neighbor_r413, &ncell)) {
        continue;
      }

      const auto lcat = DominantEdgeCategory(lcell.quad_categories[lq0],
                                             lcell.quad_categories[lq1]);
      const auto ncat = DominantEdgeCategory(ncell.quad_categories[nq0],
                                             ncell.quad_categories[nq1]);

      // Flag walkable/stairs vs hard-blocked (Solid/Pit) mismatches at border.
      const bool l_foot = (lcat == OverworldCollisionCategory::kWalkable ||
                           lcat == OverworldCollisionCategory::kStairs);
      const bool n_foot = (ncat == OverworldCollisionCategory::kWalkable ||
                           ncat == OverworldCollisionCategory::kStairs);
      const bool l_block = IsHardBlockedCategory(lcat);
      const bool n_block = IsHardBlockedCategory(ncat);
      if ((l_foot && n_block) || (l_block && n_foot)) {
        OverworldSeamMismatch mismatch;
        mismatch.map_id = map_id;
        mismatch.neighbor_map_id = neighbor_id;
        mismatch.direction = edge.dir;
        mismatch.local_tx = lx;
        mismatch.local_ty = ly;
        mismatch.neighbor_tx = nx;
        mismatch.neighbor_ty = ny;
        mismatch.world_x = (map_col * kTilesPerAxis + lx) * 16 + 8;
        mismatch.world_y = (map_row * kTilesPerAxis + ly) * 16 + 8;
        mismatch.local_tile16 = lcell.tile16_id;
        mismatch.neighbor_tile16 = ncell.tile16_id;
        mismatch.local_category = lcat;
        mismatch.neighbor_category = ncat;
        mismatch.description = absl::StrFormat(
            "%s seam ($%02X <-> $%02X) @ (%d,%d): %s ($%03X) vs %s ($%03X)",
            OverworldSeamDirectionName(edge.dir), map_id, neighbor_id, lx, ly,
            OverworldCollisionCategoryName(lcat), lcell.tile16_id,
            OverworldCollisionCategoryName(ncat), ncell.tile16_id);
        report.seam_mismatches.push_back(std::move(mismatch));
      }
    }
  }

  // Audit all non-deleted entrances, holes, and exits whose world coordinate
  // falls inside `map_id`.
  const int map_x0 = map_col * 512;
  const int map_y0 = map_row * 512;

  auto audit_endpoint = [&](bool is_exit, bool is_hole, int idx,
                            uint16_t target_id, int entity_map_id, int wx,
                            int wy) {
    if (entity_map_id / kMapsPerWorld != world) {
      return;
    }
    if (wx < map_x0 || wx >= map_x0 + 512 || wy < map_y0 ||
        wy >= map_y0 + 512) {
      return;
    }
    const int lx = std::clamp((wx - map_x0) / 16, 0, kTilesPerAxis - 1);
    const int ly = std::clamp((wy - map_y0) / 16, 0, kTilesPerAxis - 1);
    const auto& cell = report.Cell(lx, ly);

    OverworldEndpointAudit ep;
    ep.is_exit = is_exit;
    ep.is_hole = is_hole;
    ep.entity_index = idx;
    ep.target_id = target_id;
    ep.map_id = map_id;
    ep.local_tx = lx;
    ep.local_ty = ly;
    ep.world_x = wx;
    ep.world_y = wy;
    ep.tile16_id = cell.tile16_id;
    ep.quad_tile_types = cell.quad_tile_types;
    ep.quad_categories = cell.quad_categories;
    ep.blocked = IsTileBlockedForEndpoint(cell, is_hole);
    if (ep.blocked) {
      ++report.blocked_endpoints;
      ep.summary =
          absl::StrFormat("BLOCKED %s #%d ($%02X) @ (%d,%d) Tile16 $%03X",
                          is_exit ? "Exit" : "Entrance", idx, target_id, lx, ly,
                          cell.tile16_id);
    } else {
      ep.summary =
          absl::StrFormat("OK %s #%d ($%02X) @ (%d,%d) Tile16 $%03X",
                          is_exit ? "Exit" : (is_hole ? "Hole" : "Entrance"),
                          idx, target_id, lx, ly, cell.tile16_id);
    }
    report.endpoint_audits.push_back(std::move(ep));
  };

  const auto& entrances = overworld.entrances();
  for (size_t i = 0; i < entrances.size(); ++i) {
    const auto& e = entrances[i];
    if (e.deleted) {
      continue;
    }
    audit_endpoint(false, e.is_hole_, static_cast<int>(i), e.entrance_id_,
                   e.map_id_, e.x_, e.y_);
  }

  if (const auto* exits = overworld.exits(); exits != nullptr) {
    for (size_t i = 0; i < exits->size(); ++i) {
      const auto& ex = (*exits)[i];
      if (ex.deleted_) {
        continue;
      }
      audit_endpoint(true, ex.is_hole_, static_cast<int>(i), ex.room_id_,
                     ex.map_id_, ex.x_player_, ex.y_player_);
    }
  }

  report.valid = true;
  return report;
}

}  // namespace yaze::zelda3
