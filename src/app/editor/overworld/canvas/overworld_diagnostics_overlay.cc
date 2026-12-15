#include "app/editor/overworld/canvas/overworld_diagnostics_overlay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/registry/content_registry.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::editor {
namespace {

constexpr int kMapGridCols = 8;
constexpr int kTilesPerMapSide = 32;
constexpr size_t kSheetByteSize = 0x1000;
constexpr int kTile8SheetStridePx = 128;
constexpr uint8_t kMinOverlordSpriteId = 0xF3;

const char* SpritePhaseLabel(int phase) {
  switch (phase) {
    case 0:
      return "Beginning";
    case 1:
      return "Pendants";
    case 2:
      return "Crystals";
    default:
      return "Unknown";
  }
}

struct CachedOverworldSpriteCatalog {
  std::mutex mutex;
  std::filesystem::path resolved_path;
  std::filesystem::path code_root;
  std::filesystem::file_time_type last_write_time{};
  bool loaded = false;
  zelda3::SpriteRequirementsCatalog catalog;
};

const zelda3::SpriteRequirementsCatalog* ResolveOverworldSpriteRequirements(
    const Rom* rom) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path candidate;
  fs::path code_root;

  if (auto* project = ContentRegistry::Context::current_project()) {
    const std::string req_path = project->SpriteRequirementsPath();
    if (!req_path.empty() && fs::is_regular_file(req_path, ec)) {
      candidate = fs::path(req_path);
      if (!project->code_folder.empty()) {
        code_root = fs::path(project->GetAbsolutePath(project->code_folder));
      } else {
        code_root = candidate.parent_path().parent_path().parent_path();
      }
    }
  }

  if (candidate.empty() && rom != nullptr && !rom->filename().empty()) {
    fs::path dir = fs::path(rom->filename()).parent_path();
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
      const fs::path probe = dir / zelda3::kProjectSpriteRequirementsPath;
      ec.clear();
      if (fs::is_regular_file(probe, ec)) {
        candidate = probe;
        code_root = dir;
        break;
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir) {
        break;
      }
      dir = parent;
    }
  }

  if (candidate.empty()) {
    return nullptr;
  }

  ec.clear();
  const auto mtime = fs::last_write_time(candidate, ec);
  if (ec) {
    return nullptr;
  }

  static CachedOverworldSpriteCatalog cache;
  std::lock_guard<std::mutex> lock(cache.mutex);
  if (cache.loaded && cache.resolved_path == candidate &&
      cache.code_root == code_root && cache.last_write_time == mtime) {
    return &cache.catalog;
  }

  auto loaded =
      zelda3::SpriteRequirementsCatalog::LoadFromFile(candidate, code_root);
  if (!loaded.ok()) {
    return nullptr;
  }
  cache.resolved_path = candidate;
  cache.code_root = code_root;
  cache.last_write_time = mtime;
  cache.catalog = std::move(*loaded);
  cache.loaded = true;
  return &cache.catalog;
}

std::string FormatAllowedSheetList(const std::vector<uint8_t>& sheets) {
  if (sheets.empty()) {
    return "none";
  }
  std::vector<std::string> parts;
  parts.reserve(sheets.size());
  for (uint8_t s : sheets) {
    parts.push_back(absl::StrFormat("$%02X", s));
  }
  return absl::StrJoin(parts, "/");
}

const char* QuadrantShortLabel(int q) {
  switch (q) {
    case 0:
      return "TL";
    case 1:
      return "TR";
    case 2:
      return "BL";
    case 3:
      return "BR";
    default:
      return "ALL";
  }
}

bool IsCliffWallTileType(uint8_t tile_type) {
  switch (tile_type) {
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x42:
    case 0x43:
    case 0x44:
      return true;
    default:
      return false;
  }
}

bool IsLedgeOrStairsOrInteractive(uint8_t tile_type) {
  if (tile_type == 0x22) {
    return true;  // Stairs
  }
  if (tile_type >= 0x28 && tile_type <= 0x2F) {
    return true;  // Jumpable cliff ledges
  }
  if (tile_type >= 0x50 && tile_type <= 0x57) {
    return true;  // Doors / triggers
  }
  return false;
}

bool IsUnusedWaterAnim5BChar(uint16_t ch) {
  switch (ch) {
    case 0x1C6:
    case 0x1C7:
    case 0x1CC:
    case 0x1D6:
    case 0x1D7:
      return true;
    default:
      return false;
  }
}

bool AreTile8PixelsAllBackdrop(const uint8_t* slot_pixels_4096, int local_ch) {
  if (slot_pixels_4096 == nullptr || local_ch < 0 || local_ch >= 64) {
    return false;
  }
  const int tile_col = local_ch % 16;
  const int tile_row = local_ch / 16;
  for (int py = 0; py < 8; ++py) {
    const int row_base =
        (tile_row * 8 + py) * kTile8SheetStridePx + tile_col * 8;
    for (int px = 0; px < 8; ++px) {
      if (!zelda3::IsOverworldBackdropPixel(slot_pixels_4096[row_base + px])) {
        return false;
      }
    }
  }
  return true;
}

std::array<gfx::TileInfo, 4> ResolveTile16Quadrants(const gfx::Tile16& tile) {
  if (tile.tiles_info[0].id_ == 0 && tile.tiles_info[1].id_ == 0 &&
      tile.tiles_info[2].id_ == 0 && tile.tiles_info[3].id_ == 0 &&
      (tile.tile0_.id_ != 0 || tile.tile1_.id_ != 0 || tile.tile2_.id_ != 0 ||
       tile.tile3_.id_ != 0)) {
    return {tile.tile0_, tile.tile1_, tile.tile2_, tile.tile3_};
  }
  return tile.tiles_info;
}

std::optional<gfx::Tile16> ResolveMapTile16(const zelda3::Overworld& overworld,
                                            int map_id, uint16_t tile16_id) {
  if (auto page_tile = overworld.FindPageTile16Definition(map_id, tile16_id)) {
    return page_tile;
  }
  const auto& tiles16 = overworld.tiles16();
  if (tile16_id < tiles16.size()) {
    return tiles16[tile16_id];
  }
  return std::nullopt;
}

void MapGridCoords(int map_id, int* out_world, int* out_col, int* out_row) {
  const int world = OverworldCanvasLayout::WorldForMap(map_id);
  const int local_map = map_id >= zelda3::kSpecialWorldMapIdStart
                            ? map_id - zelda3::kSpecialWorldMapIdStart
                            : (map_id >= zelda3::kDarkWorldMapIdStart
                                   ? map_id - zelda3::kDarkWorldMapIdStart
                                   : map_id);
  *out_world = world;
  *out_col = local_map % kMapGridCols;
  *out_row = local_map / kMapGridCols;
}

void BuildEndpointPinMask(const zelda3::Overworld& overworld, int map_id,
                          std::array<bool, 32 * 32>* pinned) {
  pinned->fill(false);
  int world = 0;
  int map_col = 0;
  int map_row = 0;
  MapGridCoords(map_id, &world, &map_col, &map_row);
  const int world_tile_x0 = map_col * kTilesPerMapSide;
  const int world_tile_y0 = map_row * kTilesPerMapSide;

  auto pin_world_tile = [&](int wx, int wy) {
    const int lx = wx - world_tile_x0;
    const int ly = wy - world_tile_y0;
    if (lx >= 0 && lx < kTilesPerMapSide && ly >= 0 && ly < kTilesPerMapSide) {
      (*pinned)[static_cast<size_t>(ly * kTilesPerMapSide + lx)] = true;
    }
  };

  auto entity_world_tile = [&](const auto& entity, int* wx, int* wy) {
    if (entity.x_ > 0 || entity.y_ > 0) {
      *wx = entity.x_ / 16;
      *wy = entity.y_ / 16;
      return;
    }
    int ew = 0;
    int ec = 0;
    int er = 0;
    MapGridCoords(entity.map_id_, &ew, &ec, &er);
    *wx = ec * kTilesPerMapSide + entity.game_x_;
    *wy = er * kTilesPerMapSide + entity.game_y_;
  };

  for (const auto& entrance : overworld.entrances()) {
    if (entrance.deleted ||
        OverworldCanvasLayout::WorldForMap(entrance.map_id_) != world) {
      continue;
    }
    int wx = 0;
    int wy = 0;
    entity_world_tile(entrance, &wx, &wy);
    pin_world_tile(wx, wy);
    if (wy > 0) {
      pin_world_tile(wx, wy - 1);
    }
  }

  if (const auto* exits = overworld.exits()) {
    for (const auto& exit : *exits) {
      if (exit.deleted_ ||
          OverworldCanvasLayout::WorldForMap(exit.map_id_) != world) {
        continue;
      }
      int wx = 0;
      int wy = 0;
      entity_world_tile(exit, &wx, &wy);
      pin_world_tile(wx, wy);
      if (wy > 0) {
        pin_world_tile(wx, wy - 1);
      }

      const auto door = zelda3::DecodeExitDoorOverlay(exit, &overworld);
      if (door.has_door() &&
          OverworldCanvasLayout::WorldForMap(door.parent_map_id) == world) {
        const int dx0 = door.world_x / 16;
        const int dy0 = door.world_y / 16;
        const int tw = std::max(1, door.width_px / 16);
        const int th = std::max(1, door.height_px / 16);
        for (int dy = 0; dy < th; ++dy) {
          for (int dx = 0; dx < tw; ++dx) {
            pin_world_tile(dx0 + dx, dy0 + dy);
          }
        }
      }
    }
  }
}

bool ShouldCheckSpecialWorldNeighborSeam(const zelda3::Overworld& overworld,
                                         int map_id, int neighbor_id) {
  if (map_id < zelda3::kSpecialWorldMapIdStart ||
      neighbor_id < zelda3::kSpecialWorldMapIdStart) {
    return true;
  }
  // Vanilla Special World slots ($80-$9F) contain disjoint arenas unless they
  // belong to the same multi-area parent group; expanded slots ($A0+) connect.
  if (map_id < 0xA0 || neighbor_id < 0xA0) {
    const auto* a = overworld.overworld_map(map_id);
    const auto* b = overworld.overworld_map(neighbor_id);
    if (a == nullptr || b == nullptr) {
      return false;
    }
    return a->area_size() != zelda3::AreaSizeEnum::SmallArea &&
           a->parent() == b->parent();
  }
  return true;
}

template <typename AuditLookupFn>
OverworldMapDiagnosticReport AnalyzeMapWithLookup(
    const zelda3::Overworld& overworld, const Rom* rom, int map_id,
    const OverworldDiagnosticOptions& options,
    const zelda3::OverworldMapCollisionAudit* precomputed_audit,
    AuditLookupFn&& lookup_audit) {
  OverworldMapDiagnosticReport report;
  report.map_id = map_id;

  const int max_maps = overworld.inspected_map_count();
  if (!overworld.is_loaded() || map_id < 0 || map_id >= max_maps) {
    return report;
  }

  const zelda3::OverworldMapCollisionAudit* audit_ptr = precomputed_audit;
  std::optional<zelda3::OverworldMapCollisionAudit> owned_audit;
  if (audit_ptr == nullptr) {
    owned_audit = zelda3::AuditOverworldMapCollision(overworld, rom, map_id,
                                                     options.collision_rules);
    audit_ptr = &(*owned_audit);
  }
  if (!audit_ptr->valid) {
    return report;
  }
  report.valid = true;

  int world = 0;
  int map_col = 0;
  int map_row = 0;
  MapGridCoords(map_id, &world, &map_col, &map_row);
  const int world_tile_x0 = map_col * kTilesPerMapSide;
  const int world_tile_y0 = map_row * kTilesPerMapSide;

  auto append_finding = [&](OverworldDiagnosticFinding f) {
    if (f.code.empty()) {
      f.code = OverworldDiagnosticRuleCode(f.rule);
    }
    f.map_id = map_id;
    f.world_tile_x = world_tile_x0 + f.local_tile_x;
    f.world_tile_y = world_tile_y0 + f.local_tile_y;
    switch (f.rule) {
      case OverworldDiagnosticRule::kSeamMismatch:
        ++report.seam_count;
        break;
      case OverworldDiagnosticRule::kCliffTileTypeLeak:
        ++report.cliff_count;
        break;
      case OverworldDiagnosticRule::kGfxIntegrity:
        ++report.gfx_count;
        break;
      case OverworldDiagnosticRule::kSpriteSheetMismatch:
        ++report.sprite_gfx_count;
        break;
    }
    if (f.severity == OverworldDiagnosticSeverity::kError) {
      ++report.error_count;
    } else {
      ++report.warning_count;
    }
    report.findings.push_back(std::move(f));
  };

  // ---------------------------------------------------------------------------
  // 1. SEAM-001: Border seam mismatches across N/S/E/W map boundaries
  // ---------------------------------------------------------------------------
  if (options.check_seams) {
    const int world_base = world == 0
                               ? 0
                               : (world == 1 ? zelda3::kDarkWorldMapIdStart
                                             : zelda3::kSpecialWorldMapIdStart);
    const int max_world_rows =
        world == 2 ? std::max(1, (max_maps - world_base + kMapGridCols - 1) /
                                     kMapGridCols)
                   : 8;

    struct SeamEdgeSpec {
      zelda3::OverworldSeamDirection dir;
      OverworldDiagnosticSubQuad sub_quad;
      int neighbor_id;
      int local_x_fixed;
      int local_y_fixed;
      int neighbor_x_fixed;
      int neighbor_y_fixed;
      bool horizontal;  // true = iterate x in 0..31; false = iterate y in 0..31
      std::array<int, 2> local_quads;
      std::array<int, 2> neighbor_quads;
    };

    std::vector<SeamEdgeSpec> edges;
    if (map_row > 0) {
      edges.push_back({zelda3::OverworldSeamDirection::kNorth,
                       OverworldDiagnosticSubQuad::kNorthEdge,
                       world_base + (map_row - 1) * kMapGridCols + map_col,
                       0,
                       0,
                       0,
                       31,
                       true,
                       {0, 1},
                       {2, 3}});
    }
    if (map_row + 1 < max_world_rows) {
      const int nid = world_base + (map_row + 1) * kMapGridCols + map_col;
      if (nid < max_maps) {
        edges.push_back({zelda3::OverworldSeamDirection::kSouth,
                         OverworldDiagnosticSubQuad::kSouthEdge,
                         nid,
                         0,
                         31,
                         0,
                         0,
                         true,
                         {2, 3},
                         {0, 1}});
      }
    }
    if (map_col > 0) {
      edges.push_back({zelda3::OverworldSeamDirection::kWest,
                       OverworldDiagnosticSubQuad::kWestEdge,
                       world_base + map_row * kMapGridCols + (map_col - 1),
                       0,
                       0,
                       31,
                       0,
                       false,
                       {0, 2},
                       {1, 3}});
    }
    if (map_col + 1 < kMapGridCols) {
      const int nid = world_base + map_row * kMapGridCols + (map_col + 1);
      if (nid < max_maps) {
        edges.push_back({zelda3::OverworldSeamDirection::kEast,
                         OverworldDiagnosticSubQuad::kEastEdge,
                         nid,
                         31,
                         0,
                         0,
                         0,
                         false,
                         {1, 3},
                         {0, 2}});
      }
    }

    for (const auto& edge : edges) {
      if (!ShouldCheckSpecialWorldNeighborSeam(overworld, map_id,
                                               edge.neighbor_id)) {
        continue;
      }
      const auto* neighbor_audit = lookup_audit(edge.neighbor_id);
      if (neighbor_audit == nullptr || !neighbor_audit->valid) {
        continue;
      }

      for (int i = 0; i < kTilesPerMapSide; ++i) {
        const int lx = edge.horizontal ? i : edge.local_x_fixed;
        const int ly = edge.horizontal ? edge.local_y_fixed : i;
        const int nx = edge.horizontal ? i : edge.neighbor_x_fixed;
        const int ny = edge.horizontal ? edge.neighbor_y_fixed : i;
        const auto& lcell = audit_ptr->Cell(lx, ly);
        const auto& ncell = neighbor_audit->Cell(nx, ny);

        bool any_mismatch = false;
        bool has_solid_mismatch = false;
        int first_lq = edge.local_quads[0];
        int first_nq = edge.neighbor_quads[0];

        for (int p = 0; p < 2; ++p) {
          const int lq = edge.local_quads[p];
          const int nq = edge.neighbor_quads[p];
          const auto lcat = lcell.quad_categories[lq];
          const auto ncat = ncell.quad_categories[nq];
          const bool lpass = zelda3::IsPassableCollisionCategory(lcat);
          const bool npass = zelda3::IsPassableCollisionCategory(ncat);
          if (lpass != npass) {
            if (!any_mismatch) {
              first_lq = lq;
              first_nq = nq;
            }
            any_mismatch = true;
            if (lcat == zelda3::OverworldCollisionCategory::kSolid ||
                ncat == zelda3::OverworldCollisionCategory::kSolid) {
              has_solid_mismatch = true;
            }
          }
        }

        if (!any_mismatch) {
          continue;
        }

        const auto lcat = lcell.quad_categories[first_lq];
        const auto ncat = ncell.quad_categories[first_nq];
        OverworldDiagnosticFinding f;
        f.rule = OverworldDiagnosticRule::kSeamMismatch;
        f.severity = has_solid_mismatch ? OverworldDiagnosticSeverity::kError
                                        : OverworldDiagnosticSeverity::kWarning;
        f.code = OverworldDiagnosticRuleCode(f.rule);
        f.local_tile_x = lx;
        f.local_tile_y = ly;
        f.sub_quad = edge.sub_quad;
        f.quadrant_index = -1;
        f.tile16_id = lcell.tile16_id;
        f.tile_type = lcell.quad_tile_types[first_lq];
        f.neighbor_map_id = edge.neighbor_id;
        f.summary = absl::StrFormat(
            "%s seam vs $%02X (%s vs %s)",
            zelda3::OverworldSeamDirectionName(edge.dir), edge.neighbor_id,
            zelda3::OverworldCollisionCategoryName(lcat),
            zelda3::OverworldCollisionCategoryName(ncat));
        f.detail = absl::StrFormat(
            "Edge %s @ (%d,%d) Tile16 $%03X (%s TT $%02X) meets $%02X "
            "(%d,%d) Tile16 $%03X (%s TT $%02X)",
            zelda3::OverworldSeamDirectionName(edge.dir), lx, ly,
            lcell.tile16_id, QuadrantShortLabel(first_lq),
            lcell.quad_tile_types[first_lq], edge.neighbor_id, nx, ny,
            ncell.tile16_id, QuadrantShortLabel(first_nq),
            ncell.quad_tile_types[first_nq]);
        append_finding(std::move(f));
      }
    }
  }

  // Resolve Tile16 definitions once per cell when needed by CLIFF or GFX rules.
  std::array<std::optional<gfx::Tile16>, 32 * 32> resolved_tiles;
  if (options.check_cliff_leaks || options.check_gfx_integrity) {
    for (int ly = 0; ly < kTilesPerMapSide; ++ly) {
      for (int lx = 0; lx < kTilesPerMapSide; ++lx) {
        const size_t idx = static_cast<size_t>(ly * kTilesPerMapSide + lx);
        resolved_tiles[idx] = ResolveMapTile16(overworld, map_id,
                                               audit_ptr->cells[idx].tile16_id);
      }
    }
  }

  // ---------------------------------------------------------------------------
  // 2. CLIFF-TT-001: Solid cliff/bank TileType leaks (0x27 & 0x00 pinholes)
  // ---------------------------------------------------------------------------
  if (options.check_cliff_leaks) {
    std::array<bool, 32 * 32> pinned{};
    BuildEndpointPinMask(overworld, map_id, &pinned);

    for (int ly = 0; ly < kTilesPerMapSide; ++ly) {
      for (int lx = 0; lx < kTilesPerMapSide; ++lx) {
        const size_t idx = static_cast<size_t>(ly * kTilesPerMapSide + lx);
        if (pinned[idx]) {
          continue;
        }
        const auto& cell = audit_ptr->cells[idx];
        const auto& tts = cell.quad_tile_types;
        const auto& tile_opt = resolved_tiles[idx];
        std::array<uint16_t, 4> tile8_ids{};
        if (tile_opt.has_value()) {
          const auto quads = ResolveTile16Quadrants(*tile_opt);
          for (int q = 0; q < 4; ++q) {
            tile8_ids[q] = quads[q].id_;
          }
        }

        // 2a. Unexpected 0x27 (door threshold) inside a cliff/solid Tile16
        int first_27_q = -1;
        bool has_cliff_solid = false;
        for (int q = 0; q < 4; ++q) {
          if (tts[q] == 0x27 && first_27_q < 0) {
            first_27_q = q;
          }
          if (IsCliffWallTileType(tts[q])) {
            has_cliff_solid = true;
          }
        }
        if (first_27_q >= 0 && has_cliff_solid) {
          // Vanilla tree canopy / roof top uses symmetric [0x27, 0x27, S, S]
          // backed by canopy Tile8 chars <= 0x005 on top row.
          const bool vanilla_canopy =
              tts[0] == 0x27 && tts[1] == 0x27 && IsCliffWallTileType(tts[2]) &&
              IsCliffWallTileType(tts[3]) && tile8_ids[0] <= 0x005 &&
              tile8_ids[1] <= 0x005;
          if (!vanilla_canopy) {
            OverworldDiagnosticFinding f;
            f.rule = OverworldDiagnosticRule::kCliffTileTypeLeak;
            f.severity = OverworldDiagnosticSeverity::kError;
            f.code = OverworldDiagnosticRuleCode(f.rule);
            f.local_tile_x = lx;
            f.local_tile_y = ly;
            f.sub_quad =
                static_cast<OverworldDiagnosticSubQuad>(first_27_q + 1);
            f.quadrant_index = first_27_q;
            f.tile16_id = cell.tile16_id;
            f.tile8_id = tile8_ids[first_27_q];
            f.tile_type = 0x27;
            f.summary = absl::StrFormat(
                "Unpinned $27 threshold in cliff Tile16 $%03X (%s)",
                cell.tile16_id, QuadrantShortLabel(first_27_q));
            f.detail = absl::StrFormat(
                "Tile16 $%03X mixes cliff/wall collision with unpinned door "
                "threshold $27 at %s (Tile8 $%03X), types "
                "[%02X,%02X,%02X,%02X]",
                cell.tile16_id, QuadrantShortLabel(first_27_q),
                tile8_ids[first_27_q], tts[0], tts[1], tts[2], tts[3]);
            append_finding(std::move(f));
            continue;
          }
        }

        // 2b. Mixed 0x00 walkable holes in pure cliff/wall Tile16s
        bool skip_structural = false;
        int walk00_quad_count = 0;
        int cliff_quad_count = 0;
        int first_walk00_q = -1;
        for (int q = 0; q < 4; ++q) {
          if (IsLedgeOrStairsOrInteractive(tts[q])) {
            skip_structural = true;
            break;
          }
          if (tts[q] == 0x00) {
            if (first_walk00_q < 0) {
              first_walk00_q = q;
            }
            ++walk00_quad_count;
          } else if (IsCliffWallTileType(tts[q])) {
            ++cliff_quad_count;
          }
        }
        if (skip_structural || walk00_quad_count + cliff_quad_count != 4 ||
            walk00_quad_count == 0 || cliff_quad_count == 0) {
          continue;
        }

        const bool is_pinhole =
            (walk00_quad_count == 1 && cliff_quad_count == 3);
        const bool is_diagonal =
            (tts[0] == 0x00 && tts[3] == 0x00 && IsCliffWallTileType(tts[1]) &&
             IsCliffWallTileType(tts[2])) ||
            (tts[1] == 0x00 && tts[2] == 0x00 && IsCliffWallTileType(tts[0]) &&
             IsCliffWallTileType(tts[3]));

        bool enclosed_half_leak = false;
        if (walk00_quad_count == 2 && !is_diagonal) {
          auto quad_is_solid = [&](int nx, int ny, int nq) {
            if (nx < 0 || nx >= kTilesPerMapSide || ny < 0 ||
                ny >= kTilesPerMapSide) {
              return false;
            }
            return audit_ptr->Cell(nx, ny).quad_categories[nq] ==
                   zelda3::OverworldCollisionCategory::kSolid;
          };
          if (tts[0] == 0x00 && tts[1] == 0x00) {
            enclosed_half_leak =
                quad_is_solid(lx, ly - 1, 2) && quad_is_solid(lx, ly - 1, 3);
          } else if (tts[2] == 0x00 && tts[3] == 0x00) {
            enclosed_half_leak =
                quad_is_solid(lx, ly + 1, 0) && quad_is_solid(lx, ly + 1, 1);
          } else if (tts[0] == 0x00 && tts[2] == 0x00) {
            enclosed_half_leak =
                quad_is_solid(lx - 1, ly, 1) && quad_is_solid(lx - 1, ly, 3);
          } else if (tts[1] == 0x00 && tts[3] == 0x00) {
            enclosed_half_leak =
                quad_is_solid(lx + 1, ly, 0) && quad_is_solid(lx + 1, ly, 2);
          }
        }

        if (is_pinhole || is_diagonal || enclosed_half_leak) {
          OverworldDiagnosticFinding f;
          f.rule = OverworldDiagnosticRule::kCliffTileTypeLeak;
          f.severity = (is_pinhole || is_diagonal)
                           ? OverworldDiagnosticSeverity::kError
                           : OverworldDiagnosticSeverity::kWarning;
          f.code = OverworldDiagnosticRuleCode(f.rule);
          f.local_tile_x = lx;
          f.local_tile_y = ly;
          f.sub_quad =
              static_cast<OverworldDiagnosticSubQuad>(first_walk00_q + 1);
          f.quadrant_index = first_walk00_q;
          f.tile16_id = cell.tile16_id;
          f.tile8_id = tile8_ids[first_walk00_q];
          f.tile_type = 0x00;
          f.summary =
              is_pinhole
                  ? absl::StrFormat("Cliff pinhole ($00 in $%03X %s)",
                                    cell.tile16_id,
                                    QuadrantShortLabel(first_walk00_q))
                  : (is_diagonal
                         ? absl::StrFormat("Diagonal cliff/walk split ($%03X)",
                                           cell.tile16_id)
                         : absl::StrFormat("Enclosed cliff $00 leak ($%03X)",
                                           cell.tile16_id));
          f.detail = absl::StrFormat(
              "Tile16 $%03X mixes walkable $00 with cliff/wall solid, types "
              "[%02X,%02X,%02X,%02X] (%s Tile8 $%03X)",
              cell.tile16_id, tts[0], tts[1], tts[2], tts[3],
              QuadrantShortLabel(first_walk00_q), tile8_ids[first_walk00_q]);
          append_finding(std::move(f));
        }
      }
    }
  }

  // ---------------------------------------------------------------------------
  // 3. GFX-INT-001: Slot 7 $1C0-$1DF anim clobbers & blank/unclaimed quads
  // ---------------------------------------------------------------------------
  if (options.check_gfx_integrity) {
    const zelda3::OverworldMap* ow_map = overworld.overworld_map(map_id);
    if (ow_map != nullptr) {
      const zelda3::GameData* game_data = ow_map->game_data();
      const auto window_world =
          game_data != nullptr ? game_data->OverworldMapWindowWorld(map_id)
                               : zelda3::WindowWorldForOverworldMap(map_id);

      bool slots_loaded = false;
      for (int s = 0; s < 8; ++s) {
        if (ow_map->GraphicsSlotHasSource(s)) {
          slots_loaded = true;
          break;
        }
      }
      auto resolved_slot_sheet = [&](int slot) -> int {
        if (slot < 0 || slot >= 8) {
          return -1;
        }
        if (slots_loaded) {
          return ow_map->GraphicsSlotHasSource(slot)
                     ? static_cast<int>(ow_map->static_graphics(slot))
                     : -1;
        }
        if (rom != nullptr && rom->is_loaded()) {
          const uint8_t eff = ow_map->MainSlotProvenance(slot).effective_sheet;
          return eff != 0 ? static_cast<int>(eff) : -1;
        }
        return -1;
      };

      const uint8_t anim_sheet = ow_map->animated_sheet() != 0
                                     ? ow_map->animated_sheet()
                                     : ow_map->animated_gfx();
      const bool anim_active = anim_sheet != 0 && anim_sheet != 0xFF;
      const int slot7_sheet = resolved_slot_sheet(7);
      const bool has_current_gfx = ow_map->current_graphics().size() >= 0x8000;
      const bool has_decoded_game_data =
          game_data != nullptr && !game_data->graphics_buffer.empty();

      absl::Span<const uint8_t> anim_pixels;
      if (anim_active && game_data != nullptr) {
        anim_pixels = game_data->GraphicsSheetPixels(anim_sheet, window_world);
      }

      for (int ly = 0; ly < kTilesPerMapSide; ++ly) {
        for (int lx = 0; lx < kTilesPerMapSide; ++lx) {
          const size_t idx = static_cast<size_t>(ly * kTilesPerMapSide + lx);
          const auto& tile_opt = resolved_tiles[idx];
          if (!tile_opt.has_value()) {
            continue;
          }
          const auto& cell = audit_ptr->cells[idx];
          const auto quads = ResolveTile16Quadrants(*tile_opt);

          int blank_quad_count = 0;
          int blank_first_q = -1;
          uint16_t blank_first_ch = 0;
          int blank_first_slot = -1;
          int blank_first_sheet = -1;
          bool blank_any_custom = false;
          bool already_errored_tile = false;

          for (int q = 0; q < 4; ++q) {
            const uint16_t ch = quads[q].id_;
            const uint8_t tt = cell.quad_tile_types[q];
            const int slot = static_cast<int>(ch >> 6);
            const int local_ch = static_cast<int>(ch & 0x3F);

            // 3a. Out-of-range Tile8 index
            if (ch >= 0x200) {
              OverworldDiagnosticFinding f;
              f.rule = OverworldDiagnosticRule::kGfxIntegrity;
              f.severity = OverworldDiagnosticSeverity::kError;
              f.code = OverworldDiagnosticRuleCode(f.rule);
              f.local_tile_x = lx;
              f.local_tile_y = ly;
              f.sub_quad = static_cast<OverworldDiagnosticSubQuad>(q + 1);
              f.quadrant_index = q;
              f.tile16_id = cell.tile16_id;
              f.tile8_id = ch;
              f.tile_type = tt;
              f.gfx_slot = slot;
              f.summary = absl::StrFormat("Out-of-range Tile8 $%03X (%s)", ch,
                                          QuadrantShortLabel(q));
              f.detail = absl::StrFormat(
                  "Tile16 $%03X quadrant %s references Tile8 $%03X outside BG "
                  "slots 0-7 ($000-$1FF)",
                  cell.tile16_id, QuadrantShortLabel(q), ch);
              append_finding(std::move(f));
              already_errored_tile = true;
              continue;
            }

            // 3b. Slot 7 $1C0-$1DF animated-tile clobber checks
            if (ch >= 0x1C0 && ch <= 0x1DF && anim_active) {
              if (slot7_sheet >= 0 && slot7_sheet != 0x59 &&
                  slot7_sheet != 0x5B && slot7_sheet != anim_sheet) {
                OverworldDiagnosticFinding f;
                f.rule = OverworldDiagnosticRule::kGfxIntegrity;
                f.severity = OverworldDiagnosticSeverity::kError;
                f.code = OverworldDiagnosticRuleCode(f.rule);
                f.local_tile_x = lx;
                f.local_tile_y = ly;
                f.sub_quad = static_cast<OverworldDiagnosticSubQuad>(q + 1);
                f.quadrant_index = q;
                f.tile16_id = cell.tile16_id;
                f.tile8_id = ch;
                f.tile_type = tt;
                f.gfx_slot = 7;
                f.gfx_sheet = slot7_sheet;
                f.summary = absl::StrFormat(
                    "Slot 7 $%03X clobbered by anim=$%02X", ch, anim_sheet);
                f.detail = absl::StrFormat(
                    "Tile16 $%03X (%s) uses Slot 7 Tile8 $%03X expecting "
                    "static "
                    "sheet $%02X, but anim=$%02X DMA overwrites $1C0-$1DF",
                    cell.tile16_id, QuadrantShortLabel(q), ch, slot7_sheet,
                    anim_sheet);
                append_finding(std::move(f));
                already_errored_tile = true;
                continue;
              }
              if (anim_sheet == 0x5B && IsUnusedWaterAnim5BChar(ch)) {
                OverworldDiagnosticFinding f;
                f.rule = OverworldDiagnosticRule::kGfxIntegrity;
                f.severity = OverworldDiagnosticSeverity::kError;
                f.code = OverworldDiagnosticRuleCode(f.rule);
                f.local_tile_x = lx;
                f.local_tile_y = ly;
                f.sub_quad = static_cast<OverworldDiagnosticSubQuad>(q + 1);
                f.quadrant_index = q;
                f.tile16_id = cell.tile16_id;
                f.tile8_id = ch;
                f.tile_type = tt;
                f.gfx_slot = 7;
                f.gfx_sheet = anim_sheet;
                f.summary = absl::StrFormat(
                    "Slot 7 $%03X hits unused anim=$5B cell", ch);
                f.detail = absl::StrFormat(
                    "Tile16 $%03X (%s) uses Tile8 $%03X which is an empty hole "
                    "on animated sheet $5B",
                    cell.tile16_id, QuadrantShortLabel(q), ch);
                append_finding(std::move(f));
                already_errored_tile = true;
                continue;
              }
              if (anim_pixels.size() == kSheetByteSize && tt != 0x20 &&
                  AreTile8PixelsAllBackdrop(anim_pixels.data(), local_ch)) {
                OverworldDiagnosticFinding f;
                f.rule = OverworldDiagnosticRule::kGfxIntegrity;
                f.severity = OverworldDiagnosticSeverity::kError;
                f.code = OverworldDiagnosticRuleCode(f.rule);
                f.local_tile_x = lx;
                f.local_tile_y = ly;
                f.sub_quad = static_cast<OverworldDiagnosticSubQuad>(q + 1);
                f.quadrant_index = q;
                f.tile16_id = cell.tile16_id;
                f.tile8_id = ch;
                f.tile_type = tt;
                f.gfx_slot = 7;
                f.gfx_sheet = anim_sheet;
                f.summary = absl::StrFormat("Slot 7 $%03X blank in anim=$%02X",
                                            ch, anim_sheet);
                f.detail = absl::StrFormat(
                    "Tile16 $%03X (%s) references blank animated Tile8 $%03X "
                    "on sheet $%02X (TT $%02X)",
                    cell.tile16_id, QuadrantShortLabel(q), ch, anim_sheet, tt);
                append_finding(std::move(f));
                already_errored_tile = true;
                continue;
              }
            }

            // 3c. Resolve source sheet & unclaimed / empty sheet checks
            int resolved_sheet = resolved_slot_sheet(slot);
            bool sheet_override = false;
            bool source_missing = false;
            if (slots_loaded) {
              const auto src = ow_map->GraphicsSourceForCharacter(ch);
              if (src.kind ==
                  zelda3::OverworldMap::GraphicsCharacterSource::Kind::kNone) {
                source_missing = true;
              } else if (src.kind ==
                         zelda3::OverworldMap::GraphicsCharacterSource::Kind::
                             kAnimatedSheet) {
                resolved_sheet = src.sheet;
              } else if (src.kind ==
                         zelda3::OverworldMap::GraphicsCharacterSource::Kind::
                             kSheet) {
                resolved_sheet = src.sheet;
                sheet_override = src.sheet_override;
              }
            } else if (resolved_sheet < 0 &&
                       !(ch >= 0x1C0 && ch <= 0x1DF && anim_active)) {
              source_missing = true;
            }

            const bool unclaimed =
                game_data != nullptr && !sheet_override &&
                resolved_sheet >= 0 &&
                game_data->IsUnclaimedGraphicsSheetForWorld(
                    static_cast<uint16_t>(resolved_sheet), window_world);

            absl::Span<const uint8_t> sheet_pixels;
            if (!sheet_override && game_data != nullptr &&
                resolved_sheet >= 0 &&
                !(ch >= 0x1C0 && ch <= 0x1DF && anim_active)) {
              sheet_pixels = game_data->GraphicsSheetPixels(
                  static_cast<uint16_t>(resolved_sheet), window_world);
            }

            const bool empty_sheet =
                has_decoded_game_data && resolved_sheet >= 0 &&
                !sheet_override &&
                !(ch >= 0x1C0 && ch <= 0x1DF && anim_active) &&
                sheet_pixels.empty();

            if (source_missing || unclaimed || empty_sheet) {
              OverworldDiagnosticFinding f;
              f.rule = OverworldDiagnosticRule::kGfxIntegrity;
              f.severity = OverworldDiagnosticSeverity::kError;
              f.code = OverworldDiagnosticRuleCode(f.rule);
              f.local_tile_x = lx;
              f.local_tile_y = ly;
              f.sub_quad = static_cast<OverworldDiagnosticSubQuad>(q + 1);
              f.quadrant_index = q;
              f.tile16_id = cell.tile16_id;
              f.tile8_id = ch;
              f.tile_type = tt;
              f.gfx_slot = slot;
              f.gfx_sheet = resolved_sheet;
              f.summary = unclaimed
                              ? absl::StrFormat(
                                    "Unclaimed sheet $%02X (%s $%03X)",
                                    resolved_sheet, QuadrantShortLabel(q), ch)
                              : absl::StrFormat("Missing GFX slot %d ($%03X)",
                                                slot, ch);
              f.detail = absl::StrFormat(
                  "Tile16 $%03X (%s) references Tile8 $%03X in slot %d "
                  "(sheet %s) which is %s for this world",
                  cell.tile16_id, QuadrantShortLabel(q), ch, slot,
                  resolved_sheet >= 0 ? absl::StrFormat("$%02X", resolved_sheet)
                                      : "none",
                  unclaimed ? "unclaimed" : "empty/missing");
              append_finding(std::move(f));
              already_errored_tile = true;
              continue;
            }

            // 3d. Blank non-pit GFX quad hole check
            if (tt == 0x20 ||
                (ch == 0x000 && tt == 0x00 && resolved_sheet < 0x80)) {
              continue;
            }
            const uint8_t* tile_slot_pixels = nullptr;
            if (has_current_gfx &&
                (slots_loaded || ow_map->GraphicsSlotHasSource(slot))) {
              tile_slot_pixels =
                  ow_map->current_graphics().data() + slot * kSheetByteSize;
            } else if (sheet_pixels.size() == kSheetByteSize) {
              tile_slot_pixels = sheet_pixels.data();
            }

            if (tile_slot_pixels != nullptr &&
                AreTile8PixelsAllBackdrop(tile_slot_pixels, local_ch)) {
              ++blank_quad_count;
              if (blank_first_q < 0) {
                blank_first_q = q;
                blank_first_ch = ch;
                blank_first_slot = slot;
                blank_first_sheet = resolved_sheet;
              }
              if (sheet_override || resolved_sheet >= 0x80) {
                blank_any_custom = true;
              }
            }
          }

          if (!already_errored_tile && blank_quad_count > 0) {
            const bool severe = (blank_quad_count == 4) || blank_any_custom;
            OverworldDiagnosticFinding f;
            f.rule = OverworldDiagnosticRule::kGfxIntegrity;
            f.severity = severe ? OverworldDiagnosticSeverity::kError
                                : OverworldDiagnosticSeverity::kWarning;
            f.code = OverworldDiagnosticRuleCode(f.rule);
            f.local_tile_x = lx;
            f.local_tile_y = ly;
            f.sub_quad = blank_quad_count == 4
                             ? OverworldDiagnosticSubQuad::kAll
                             : static_cast<OverworldDiagnosticSubQuad>(
                                   blank_first_q + 1);
            f.quadrant_index = blank_quad_count == 4 ? -1 : blank_first_q;
            f.tile16_id = cell.tile16_id;
            f.tile8_id = blank_first_ch;
            f.tile_type = cell.quad_tile_types[blank_first_q];
            f.gfx_slot = blank_first_slot;
            f.gfx_sheet = blank_first_sheet;
            f.summary = absl::StrFormat("Blank non-pit GFX %s ($%03X / $%03X)",
                                        blank_quad_count == 4
                                            ? "tile"
                                            : QuadrantShortLabel(blank_first_q),
                                        cell.tile16_id, blank_first_ch);
            f.detail = absl::StrFormat(
                "Tile16 $%03X has %d blank non-pit Tile8 quad(s) starting at "
                "%s ($%03X, slot %d, sheet %s, TT $%02X)",
                cell.tile16_id, blank_quad_count,
                QuadrantShortLabel(blank_first_q), blank_first_ch,
                blank_first_slot,
                blank_first_sheet >= 0
                    ? absl::StrFormat("$%02X", blank_first_sheet)
                    : "none",
                cell.quad_tile_types[blank_first_q]);
            append_finding(std::move(f));
          }
        }
      }
    }
  }

  // ---------------------------------------------------------------------------
  // 4. SPR-GFX-001: Overworld sprite sheet load checks across all 3 phases
  // ---------------------------------------------------------------------------
  if (options.check_sprite_gfx && rom != nullptr && rom->is_loaded()) {
    const zelda3::OverworldMap* ow_map = overworld.overworld_map(map_id);
    int parent_id = map_id;
    if (ow_map != nullptr) {
      const int candidate_parent = static_cast<int>(ow_map->parent());
      if (candidate_parent >= 0 && candidate_parent < max_maps) {
        parent_id = candidate_parent;
      }
    }
    const zelda3::OverworldMap* parent_map = overworld.overworld_map(parent_id);
    if (parent_map == nullptr) {
      parent_map = ow_map;
    }

    const zelda3::SpriteRequirementsCatalog* catalog =
        options.sprite_requirements != nullptr
            ? options.sprite_requirements
            : ResolveOverworldSpriteRequirements(rom);

    for (int phase = 0; phase < 3; ++phase) {
      const auto phase_sprites = overworld.sprites(phase);
      std::vector<const zelda3::Sprite*> map_sprites;
      std::vector<uint8_t> present_ids;
      for (const auto& sprite : phase_sprites) {
        if (sprite.deleted() || sprite.map_id() != map_id) {
          continue;
        }
        map_sprites.push_back(&sprite);
        present_ids.push_back(sprite.id());
      }
      if (map_sprites.empty()) {
        continue;
      }

      const uint8_t spr_gfx =
          parent_map != nullptr ? parent_map->sprite_graphics(phase) : 0;
      const auto loc_ctx = zelda3::BuildOverworldSpriteLocationContext(
          *rom, map_id, parent_id, phase, spr_gfx, present_ids,
          /*apply_oracle_load_overrides=*/true,
          catalog ? &catalog->contracts() : nullptr);
      if (!loc_ctx.ok()) {
        continue;
      }

      for (const auto* sprite : map_sprites) {
        if (sprite->id() >= kMinOverlordSpriteId) {
          continue;
        }
        const auto eval =
            zelda3::EvaluateSpriteLocationLoad(sprite->id(), *loc_ctx, catalog);
        if (eval.status != zelda3::SpriteLoadStatus::kMissingSheet) {
          continue;
        }

        int lx = 0;
        int ly = 0;
        if (sprite->x() > 0 || sprite->y() > 0) {
          lx = std::clamp((sprite->x() / 16) - world_tile_x0, 0,
                          kTilesPerMapSide - 1);
          ly = std::clamp((sprite->y() / 16) - world_tile_y0, 0,
                          kTilesPerMapSide - 1);
        } else {
          lx = std::clamp<int>(sprite->nx(), 0, kTilesPerMapSide - 1);
          ly = std::clamp<int>(sprite->ny(), 0, kTilesPerMapSide - 1);
        }

        const std::string sprite_label =
            !eval.resolved_name.empty() ? eval.resolved_name : sprite->name();
        const int req_slot = eval.expected_primary.has_value()
                                 ? static_cast<int>(eval.expected_primary->slot)
                                 : -1;
        const std::string allowed_str =
            eval.expected_primary.has_value()
                ? FormatAllowedSheetList(eval.expected_primary->allowed_sheets)
                : "unknown";

        OverworldDiagnosticFinding f;
        f.rule = OverworldDiagnosticRule::kSpriteSheetMismatch;
        f.severity = OverworldDiagnosticSeverity::kWarning;
        f.code = OverworldDiagnosticRuleCode(f.rule);
        f.local_tile_x = lx;
        f.local_tile_y = ly;
        f.sub_quad = OverworldDiagnosticSubQuad::kAll;
        f.quadrant_index = -1;
        f.gfx_slot = req_slot;
        f.gfx_sheet = static_cast<int>(eval.actual_primary_sheet);
        f.sprite_id = static_cast<int>(sprite->id());
        f.sprite_phase = phase;
        f.summary =
            absl::StrFormat("Sprite $%02X %s missing sheet (%s)", sprite->id(),
                            sprite_label.c_str(), SpritePhaseLabel(phase));
        f.detail = absl::StrFormat(
            "Map $%02X (parent $%02X, %s spr_gfx $%02X): sprite $%02X (%s) at "
            "(%d,%d) requires slot %d in {%s}, loaded $%02X.",
            map_id, parent_id, SpritePhaseLabel(phase), spr_gfx, sprite->id(),
            sprite_label.c_str(), lx, ly, req_slot, allowed_str.c_str(),
            eval.actual_primary_sheet);
        append_finding(std::move(f));
      }
    }
  }

  return report;
}

ImVec4 BlendThemeColors(const ImVec4& a, const ImVec4& b, float t) {
  ImVec4 mixed = gui::MixOklab(a, b, t);
  mixed.w = 1.0f;
  return mixed;
}

inline ImVec4 WithAlpha(ImVec4 c, float a) {
  c.w = a;
  return c;
}

ImVec4 BaseColorForFinding(const OverworldDiagnosticFinding& f) {
  const ImVec4 err = gui::GetErrorVec4();
  const ImVec4 warn = gui::GetWarningVec4();
  const ImVec4 accent = gui::GetAccentColor();
  const ImVec4 primary = gui::GetPrimaryVec4();
  switch (f.rule) {
    case OverworldDiagnosticRule::kSeamMismatch:
      return f.severity == OverworldDiagnosticSeverity::kError ? err : warn;
    case OverworldDiagnosticRule::kCliffTileTypeLeak:
      return f.severity == OverworldDiagnosticSeverity::kError
                 ? BlendThemeColors(err, warn, 0.45f)
                 : warn;
    case OverworldDiagnosticRule::kGfxIntegrity:
      return f.severity == OverworldDiagnosticSeverity::kError
                 ? accent
                 : BlendThemeColors(accent, primary, 0.4f);
    case OverworldDiagnosticRule::kSpriteSheetMismatch:
      return warn;
  }
  return err;
}

void ComputeSubQuadCanvasBounds(OverworldDiagnosticSubQuad sub_quad,
                                float tile_x0, float tile_y0, float tile_sz,
                                ImVec2* out_fill_min, ImVec2* out_fill_max,
                                ImVec2* out_edge_min, ImVec2* out_edge_max,
                                bool* has_edge_strip) {
  const float half = tile_sz * 0.5f;
  const float bar = std::max(2.0f, tile_sz * 0.22f);
  *has_edge_strip = false;
  switch (sub_quad) {
    case OverworldDiagnosticSubQuad::kTopLeft:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + half, tile_y0 + half);
      break;
    case OverworldDiagnosticSubQuad::kTopRight:
      *out_fill_min = ImVec2(tile_x0 + half, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + half);
      break;
    case OverworldDiagnosticSubQuad::kBottomLeft:
      *out_fill_min = ImVec2(tile_x0, tile_y0 + half);
      *out_fill_max = ImVec2(tile_x0 + half, tile_y0 + tile_sz);
      break;
    case OverworldDiagnosticSubQuad::kBottomRight:
      *out_fill_min = ImVec2(tile_x0 + half, tile_y0 + half);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      break;
    case OverworldDiagnosticSubQuad::kNorthEdge:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *out_edge_min = ImVec2(tile_x0, tile_y0);
      *out_edge_max = ImVec2(tile_x0 + tile_sz, tile_y0 + bar);
      *has_edge_strip = true;
      break;
    case OverworldDiagnosticSubQuad::kSouthEdge:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *out_edge_min = ImVec2(tile_x0, tile_y0 + tile_sz - bar);
      *out_edge_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *has_edge_strip = true;
      break;
    case OverworldDiagnosticSubQuad::kWestEdge:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *out_edge_min = ImVec2(tile_x0, tile_y0);
      *out_edge_max = ImVec2(tile_x0 + bar, tile_y0 + tile_sz);
      *has_edge_strip = true;
      break;
    case OverworldDiagnosticSubQuad::kEastEdge:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *out_edge_min = ImVec2(tile_x0 + tile_sz - bar, tile_y0);
      *out_edge_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      *has_edge_strip = true;
      break;
    case OverworldDiagnosticSubQuad::kAll:
    default:
      *out_fill_min = ImVec2(tile_x0, tile_y0);
      *out_fill_max = ImVec2(tile_x0 + tile_sz, tile_y0 + tile_sz);
      break;
  }
}

}  // namespace

const char* OverworldDiagnosticRuleCode(OverworldDiagnosticRule rule) {
  switch (rule) {
    case OverworldDiagnosticRule::kSeamMismatch:
      return "SEAM-001";
    case OverworldDiagnosticRule::kCliffTileTypeLeak:
      return "CLIFF-TT-001";
    case OverworldDiagnosticRule::kGfxIntegrity:
      return "GFX-INT-001";
    case OverworldDiagnosticRule::kSpriteSheetMismatch:
      return "SPR-GFX-001";
  }
  return "SEAM-001";
}

const char* OverworldDiagnosticRuleLabel(OverworldDiagnosticRule rule) {
  switch (rule) {
    case OverworldDiagnosticRule::kSeamMismatch:
      return "Border Seam Mismatch";
    case OverworldDiagnosticRule::kCliffTileTypeLeak:
      return "Cliff TileType Leak";
    case OverworldDiagnosticRule::kGfxIntegrity:
      return "GFX Integrity / Anim Clobber";
    case OverworldDiagnosticRule::kSpriteSheetMismatch:
      return "Sprite Sheet Not Loaded";
  }
  return "Unknown";
}

const char* OverworldDiagnosticSeverityLabel(
    OverworldDiagnosticSeverity severity) {
  return severity == OverworldDiagnosticSeverity::kError ? "Error" : "Warning";
}

const char* OverworldDiagnosticSubQuadLabel(
    OverworldDiagnosticSubQuad sub_quad) {
  switch (sub_quad) {
    case OverworldDiagnosticSubQuad::kTopLeft:
      return "TL";
    case OverworldDiagnosticSubQuad::kTopRight:
      return "TR";
    case OverworldDiagnosticSubQuad::kBottomLeft:
      return "BL";
    case OverworldDiagnosticSubQuad::kBottomRight:
      return "BR";
    case OverworldDiagnosticSubQuad::kNorthEdge:
      return "North Edge";
    case OverworldDiagnosticSubQuad::kSouthEdge:
      return "South Edge";
    case OverworldDiagnosticSubQuad::kWestEdge:
      return "West Edge";
    case OverworldDiagnosticSubQuad::kEastEdge:
      return "East Edge";
    case OverworldDiagnosticSubQuad::kAll:
    default:
      return "Full Tile";
  }
}

OverworldMapDiagnosticReport AnalyzeOverworldMapDiagnostics(
    const zelda3::Overworld& overworld, const Rom* rom, int map_id,
    const OverworldDiagnosticOptions& options,
    const zelda3::OverworldMapCollisionAudit* precomputed_audit) {
  std::unordered_map<int, zelda3::OverworldMapCollisionAudit> neighbor_audits;
  auto lookup_audit =
      [&](int target_id) -> const zelda3::OverworldMapCollisionAudit* {
    if (target_id == map_id && precomputed_audit != nullptr) {
      return precomputed_audit;
    }
    auto [it, inserted] = neighbor_audits.try_emplace(target_id);
    if (inserted) {
      it->second = zelda3::AuditOverworldMapCollision(overworld, rom, target_id,
                                                      options.collision_rules);
    }
    return &it->second;
  };
  return AnalyzeMapWithLookup(overworld, rom, map_id, options,
                              precomputed_audit, lookup_audit);
}

void OverworldDiagnosticsOverlay::InvalidateAll() {
  cache_.clear();
  ++revision_;
}

void OverworldDiagnosticsOverlay::InvalidateMap(int map_id) {
  if (map_id < 0) {
    InvalidateAll();
    return;
  }
  cache_.erase(map_id);
  ++revision_;
}

void OverworldDiagnosticsOverlay::InvalidateMapAndNeighbors(int map_id) {
  if (map_id < 0) {
    InvalidateAll();
    return;
  }
  cache_.erase(map_id);
  int world = 0;
  int col = 0;
  int row = 0;
  MapGridCoords(map_id, &world, &col, &row);
  const int world_base = world == 0
                             ? 0
                             : (world == 1 ? zelda3::kDarkWorldMapIdStart
                                           : zelda3::kSpecialWorldMapIdStart);
  if (row > 0) {
    cache_.erase(world_base + (row - 1) * kMapGridCols + col);
  }
  if (row + 1 < kMapGridCols) {
    cache_.erase(world_base + (row + 1) * kMapGridCols + col);
  }
  if (col > 0) {
    cache_.erase(world_base + row * kMapGridCols + (col - 1));
  }
  if (col + 1 < kMapGridCols) {
    cache_.erase(world_base + row * kMapGridCols + (col + 1));
  }
  ++revision_;
}

const OverworldMapDiagnosticReport&
OverworldDiagnosticsOverlay::GetOrComputeReport(
    const zelda3::Overworld& overworld, const Rom* rom, int map_id) {
  auto it = cache_.find(map_id);
  if (it != cache_.end()) {
    return it->second;
  }
  auto report =
      AnalyzeOverworldMapDiagnostics(overworld, rom, map_id, options_);
  auto [inserted, _] = cache_.emplace(map_id, std::move(report));
  return inserted->second;
}

bool OverworldDiagnosticsOverlay::MatchesOverlayFilter(
    const OverworldDiagnosticFinding& finding) const {
  if (errors_only_ && finding.severity != OverworldDiagnosticSeverity::kError) {
    return false;
  }
  switch (finding.rule) {
    case OverworldDiagnosticRule::kSeamMismatch:
      return show_seam_rule_;
    case OverworldDiagnosticRule::kCliffTileTypeLeak:
      return show_cliff_rule_;
    case OverworldDiagnosticRule::kGfxIntegrity:
      return show_gfx_rule_;
    case OverworldDiagnosticRule::kSpriteSheetMismatch:
      return show_sprite_gfx_rule_;
  }
  return true;
}

void OverworldDiagnosticsOverlay::Draw(const gui::CanvasRuntime& rt,
                                       const OverworldCanvasLayout& layout,
                                       int current_world, int current_map_id,
                                       const zelda3::Overworld& overworld,
                                       const Rom* rom) {
  if (!visible_ || rt.draw_list == nullptr || !overworld.is_loaded()) {
    return;
  }

  const float scale = std::max(0.01f, rt.scale);
  const ImVec2 base_screen(rt.canvas_p0.x + rt.scrolling.x,
                           rt.canvas_p0.y + rt.scrolling.y);
  const ImVec2 view_min = rt.canvas_p0;
  const ImVec2 view_max(rt.canvas_p0.x + rt.canvas_sz.x,
                        rt.canvas_p0.y + rt.canvas_sz.y);

  const int max_maps = overworld.inspected_map_count();
  const float fill_alpha = std::clamp(opacity_, 0.08f, 0.75f);
  const float border_thickness =
      std::clamp(1.25f * std::sqrt(scale), 1.25f, 3.0f);
  const ImVec4 primary_col = gui::GetPrimaryVec4();

  auto draw_one_map = [&](int map_id) {
    if (map_id < 0 || map_id >= max_maps) {
      return;
    }
    if (layout.mode() != OverworldCanvasLayoutMode::kUnified &&
        OverworldCanvasLayout::WorldForMap(map_id) != current_world) {
      return;
    }

    const ImVec2 map_origin_1x = layout.MapOrigin(map_id);
    const float map_px = static_cast<float>(kOverworldMapSizePx) * scale;
    const ImVec2 map_min(base_screen.x + map_origin_1x.x * scale,
                         base_screen.y + map_origin_1x.y * scale);
    const ImVec2 map_max(map_min.x + map_px, map_min.y + map_px);
    if (map_max.x < view_min.x || map_min.x > view_max.x ||
        map_max.y < view_min.y || map_min.y > view_max.y) {
      return;
    }

    const auto& report = GetOrComputeReport(overworld, rom, map_id);
    if (!report.valid) {
      return;
    }

    const float tile_sz = 16.0f * scale;
    for (const auto& f : report.findings) {
      if (!MatchesOverlayFilter(f)) {
        continue;
      }

      const float tile_x0 =
          base_screen.x +
          (map_origin_1x.x + static_cast<float>(f.local_tile_x * 16)) * scale;
      const float tile_y0 =
          base_screen.y +
          (map_origin_1x.y + static_cast<float>(f.local_tile_y * 16)) * scale;
      if (tile_x0 + tile_sz < view_min.x || tile_x0 > view_max.x ||
          tile_y0 + tile_sz < view_min.y || tile_y0 > view_max.y) {
        continue;
      }

      ImVec2 fill_min;
      ImVec2 fill_max;
      ImVec2 edge_min;
      ImVec2 edge_max;
      bool has_edge = false;
      ComputeSubQuadCanvasBounds(f.sub_quad, tile_x0, tile_y0, tile_sz,
                                 &fill_min, &fill_max, &edge_min, &edge_max,
                                 &has_edge);

      ImVec4 color = BaseColorForFinding(f);
      const ImU32 fill_u32 =
          ImGui::ColorConvertFloat4ToU32(WithAlpha(color, fill_alpha));
      const ImU32 border_u32 =
          ImGui::ColorConvertFloat4ToU32(WithAlpha(color, 0.94f));

      rt.draw_list->AddRectFilled(fill_min, fill_max, fill_u32);
      rt.draw_list->AddRect(fill_min, fill_max, border_u32, 0.0f,
                            border_thickness);
      if (has_edge) {
        rt.draw_list->AddRectFilled(edge_min, edge_max, border_u32);
      }

      // Draw crisp rule badge dot or code when zoomed in far enough
      if (tile_sz >= 22.0f) {
        const char* tag = "G";
        switch (f.rule) {
          case OverworldDiagnosticRule::kSeamMismatch:
            tag = "S";
            break;
          case OverworldDiagnosticRule::kCliffTileTypeLeak:
            tag = "C";
            break;
          case OverworldDiagnosticRule::kGfxIntegrity:
            tag = "G";
            break;
          case OverworldDiagnosticRule::kSpriteSheetMismatch:
            tag = "SP";
            break;
        }
        const ImVec2 badge_pos(fill_min.x + 2.0f, fill_min.y + 1.0f);
        ImVec4 shadow_vec = gui::GetShadowVec4();
        shadow_vec.w = 0.86f;
        ImVec4 text_vec = gui::GetTextPrimaryVec4();
        text_vec.w = 0.96f;
        rt.draw_list->AddText(ImVec2(badge_pos.x + 1.0f, badge_pos.y + 1.0f),
                              ImGui::ColorConvertFloat4ToU32(shadow_vec), tag);
        rt.draw_list->AddText(badge_pos,
                              ImGui::ColorConvertFloat4ToU32(text_vec), tag);
      }
    }

    // Highlight focused jump target on top using primary theme accent
    if (highlighted_target_.valid() && highlighted_target_.map_id == map_id) {
      const float hx0 =
          base_screen.x +
          (map_origin_1x.x +
           static_cast<float>(highlighted_target_.local_tile_x * 16)) *
              scale;
      const float hy0 =
          base_screen.y +
          (map_origin_1x.y +
           static_cast<float>(highlighted_target_.local_tile_y * 16)) *
              scale;
      const ImVec2 hmin(hx0 - 2.0f, hy0 - 2.0f);
      const ImVec2 hmax(hx0 + tile_sz + 2.0f, hy0 + tile_sz + 2.0f);
      ImVec4 shadow_vec = gui::GetShadowVec4();
      shadow_vec.w = 0.82f;
      const ImU32 primary_u32 =
          ImGui::ColorConvertFloat4ToU32(WithAlpha(primary_col, 0.98f));
      rt.draw_list->AddRect(hmin, hmax,
                            ImGui::ColorConvertFloat4ToU32(shadow_vec), 2.0f,
                            border_thickness + 2.0f);
      rt.draw_list->AddRect(hmin, hmax, primary_u32, 2.0f,
                            border_thickness + 0.5f);
    }
  };

  if (current_map_only_) {
    draw_one_map(current_map_id);
  } else {
    const int world_start =
        layout.mode() == OverworldCanvasLayoutMode::kUnified
            ? 0
            : (current_world == 0
                   ? 0
                   : (current_world == 1 ? zelda3::kDarkWorldMapIdStart
                                         : zelda3::kSpecialWorldMapIdStart));
    const int world_end = layout.mode() == OverworldCanvasLayoutMode::kUnified
                              ? max_maps
                              : std::min(max_maps, world_start + 0x40);
    for (int id = world_start; id < world_end; ++id) {
      draw_one_map(id);
    }
  }

  // Hover tooltip summarizing diagnostics under the hovered Tile16
  const bool show_hover_details =
      show_hover_tooltip_ && rt.hovered && !ImGui::IsAnyMouseDown();
  if (show_hover_details) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const ImVec2 canvas_1x((mouse.x - base_screen.x) / scale,
                           (mouse.y - base_screen.y) / scale);
    const auto hovered_map = layout.MapAt(canvas_1x, current_world, max_maps);
    if (hovered_map.has_value() &&
        (!current_map_only_ || *hovered_map == current_map_id)) {
      const ImVec2 map_origin = layout.MapOrigin(*hovered_map);
      const int tx =
          static_cast<int>(std::floor((canvas_1x.x - map_origin.x) / 16.0f));
      const int ty =
          static_cast<int>(std::floor((canvas_1x.y - map_origin.y) / 16.0f));
      if (tx >= 0 && tx < kTilesPerMapSide && ty >= 0 &&
          ty < kTilesPerMapSide) {
        const auto& report = GetOrComputeReport(overworld, rom, *hovered_map);
        std::vector<const OverworldDiagnosticFinding*> hits;
        for (const auto& f : report.findings) {
          if (f.local_tile_x == tx && f.local_tile_y == ty &&
              MatchesOverlayFilter(f)) {
            hits.push_back(&f);
          }
        }
        if (!hits.empty() &&
            ImGui::
                BeginTooltip()) {  // yaze-lint: allow-tooltip (gated by show_hover_details)
          if (hits.front()->sprite_id >= 0) {
            ImGui::TextColored(
                primary_col,
                "Map $%02X (%d, %d)  |  Sprite $%02X (%s)  (%zu finding%s)",
                *hovered_map, tx, ty, hits.front()->sprite_id,
                SpritePhaseLabel(hits.front()->sprite_phase), hits.size(),
                hits.size() == 1 ? "" : "s");
          } else {
            ImGui::TextColored(
                primary_col,
                "Map $%02X (%d, %d)  |  Tile16 $%03X  (%zu finding%s)",
                *hovered_map, tx, ty, hits.front()->tile16_id, hits.size(),
                hits.size() == 1 ? "" : "s");
          }
          ImGui::Separator();
          const size_t shown = std::min<size_t>(hits.size(), 6);
          for (size_t i = 0; i < shown; ++i) {
            const auto* f = hits[i];
            const ImVec4 c = BaseColorForFinding(*f);
            ImGui::TextColored(c, "[%s] %s  |  %s", f->code.c_str(),
                               OverworldDiagnosticSeverityLabel(f->severity),
                               OverworldDiagnosticSubQuadLabel(f->sub_quad));
            ImGui::TextWrapped("%s", f->detail.c_str());
          }
          if (hits.size() > shown) {
            ImGui::TextDisabled("+ %zu more at this tile", hits.size() - shown);
          }
          ImGui::EndTooltip();
        }
      }
    }
  }
}

}  // namespace yaze::editor
