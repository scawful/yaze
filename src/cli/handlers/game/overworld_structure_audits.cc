#include "cli/handlers/game/overworld_structure_audits.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "app/gfx/types/snes_tile.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/util/hex_util.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::cli::handlers {
namespace {

using resources::ArgumentParser;
using resources::CommandHandler;
using resources::OutputFormatter;

bool ValidGrid(const MapGrid& map) {
  return map.cells.size() == static_cast<size_t>(kOwMapCells);
}

bool InWorld(const MapGrid& map, const GrammarOptions& options) {
  return options.world < 0 || OverworldWorld(map.map_id) == options.world;
}

bool Cell(const MapGrid& map, int x, int y, uint16_t* out) {
  if (!ValidGrid(map) || x < 0 || y < 0 || x >= kOwMapSide || y >= kOwMapSide) {
    return false;
  }
  *out = map.cells[static_cast<size_t>(y * kOwMapSide + x)];
  return true;
}

uint16_t At(const MapGrid& map, int x, int y) {
  uint16_t tile = 0;
  Cell(map, x, y, &tile);
  return tile;
}

bool IsRim(uint16_t tile) {
  return tile == kSkyRimWest || tile == kSkyRimEast;
}

bool IsFlatFill(uint16_t tile) {
  return tile == kSkyFlatFillA || tile == kSkyFlatFillB;
}

bool IsFallBody(uint16_t tile) {
  return tile == kFallBodyA || tile == kFallBodyB;
}

bool IsSplash(uint16_t tile) {
  return tile == kFallSplashA || tile == kFallSplashB;
}

bool IsOpenWater(uint16_t tile) {
  return tile == kOpenWaterA || tile == kOpenWaterB;
}

bool IsDryCliff(uint16_t tile) {
  return tile == kDryCliffA || tile == kDryCliffB || tile == kDryCliffC;
}

bool IsColumnTile(uint16_t tile) {
  return IsFallBody(tile) || IsSplash(tile) || tile == kFallCrest;
}

bool IsWaterFamily(uint16_t tile) {
  return IsColumnTile(tile) || IsOpenWater(tile) || tile == kSouthWave ||
         tile == kWaterSpeckleA || tile == kWaterSpeckleB;
}

bool IsWaterEdge(uint16_t tile) {
  return IsWaterFamily(tile);
}

bool SurroundedBy(const MapGrid& map, int x, int y, uint16_t id) {
  int neighbors = 0;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0) {
        continue;
      }
      uint16_t tile = 0;
      if (!Cell(map, x + dx, y + dy, &tile)) {
        continue;
      }
      ++neighbors;
      if (tile != id) {
        return false;
      }
    }
  }
  return neighbors >= 3;
}

bool CapPosition(const MapGrid& map, int x, int y) {
  uint16_t south = 0;
  if (!Cell(map, x, y + 1, &south)) {
    return false;
  }
  if (IsRim(south)) {
    return true;
  }
  uint16_t below = 0;
  return IsFlatFill(south) && Cell(map, x, y + 2, &below) && IsRim(below);
}

void SortFindings(std::vector<GrammarFinding>* findings) {
  std::sort(findings->begin(), findings->end(),
            [](const GrammarFinding& a, const GrammarFinding& b) {
              if (a.map_id != b.map_id) {
                return a.map_id < b.map_id;
              }
              if (a.y != b.y) {
                return a.y < b.y;
              }
              if (a.x != b.x) {
                return a.x < b.x;
              }
              if (a.kind != b.kind) {
                return a.kind < b.kind;
              }
              return a.slot < b.slot;
            });
}

int CountScanned(const std::vector<MapGrid>& maps,
                 const GrammarOptions& options) {
  int count = 0;
  for (const auto& map : maps) {
    if (InWorld(map, options) && ValidGrid(map)) {
      ++count;
    }
  }
  return count;
}

bool KeepMap(const GrammarOptions& options, int map_id) {
  return !options.only_map.has_value() || *options.only_map == map_id;
}

std::string IndexList(uint64_t bits) {
  std::string text;
  for (int index = 0; index < 64; ++index) {
    if (((bits >> index) & 1ULL) == 0) {
      continue;
    }
    if (!text.empty()) {
      text += ",";
    }
    text += absl::StrFormat("0x%02X", index);
  }
  return text;
}

std::optional<int> StrictMode(const std::unordered_map<int, int>& counts) {
  int best = 0;
  int best_key = -1;
  int winners = 0;
  for (const auto& [key, count] : counts) {
    if (count > best) {
      best = count;
      best_key = key;
      winners = 1;
    } else if (count == best) {
      ++winners;
    }
  }
  if (winners != 1) {
    return std::nullopt;
  }
  return best_key;
}

const SlotUse* UseFor(const SheetLeakCatalog& catalog, int map_id,
                      uint16_t tile) {
  for (auto it = catalog.page_overrides.rbegin();
       it != catalog.page_overrides.rend(); ++it) {
    if (it->map_id == map_id && it->tile_id == tile) {
      return &it->use;
    }
  }
  if (tile < catalog.base.size()) {
    return &catalog.base[tile];
  }
  return nullptr;
}

SlotUse SlotUseFromTile16(const gfx::Tile16& tile) {
  const gfx::TileInfo parts[4] = {tile.tile0_, tile.tile1_, tile.tile2_,
                                  tile.tile3_};
  SlotUse use;
  for (const auto& info : parts) {
    const int id = info.id_ & 0x1FF;
    if (id == 0) {
      continue;
    }
    const int slot = id / 64;
    const int index = id % 64;
    if (slot < 0 || slot >= 8) {
      continue;
    }
    use.mask = static_cast<uint8_t>(use.mask | (1u << slot));
    use.index_bits[static_cast<size_t>(slot)] |= 1ULL << index;
    use.palette[static_cast<size_t>(slot)] = info.palette_;
  }
  return use;
}

std::string HexMap(int map_id) {
  return absl::StrFormat("0x%02X", map_id);
}

std::string HexTile(uint16_t tile) {
  return absl::StrFormat("0x%03X", tile);
}

std::string HexByte(int value) {
  return absl::StrFormat("0x%02X", value);
}

absl::StatusOr<GrammarOptions> ParseGrammarOptions(
    const ArgumentParser& parser) {
  GrammarOptions options;
  if (const auto world = parser.GetString("world");
      world.has_value() && !world->empty()) {
    const std::string lower = absl::AsciiStrToLower(*world);
    if (lower == "all") {
      options.world = -1;
    } else if (lower == "light") {
      options.world = 0;
    } else if (lower == "dark") {
      options.world = 1;
    } else if (lower == "special") {
      options.world = 2;
    } else {
      return absl::InvalidArgumentError(
          "--world must be light, dark, special, or all");
    }
  }
  if (const auto map = parser.GetString("map");
      map.has_value() && !map->empty()) {
    int value = -1;
    if (!util::ParseHexString(*map, &value) || value < 0 ||
        value >= zelda3::kExpandedMapCount) {
      return absl::InvalidArgumentError(
          "--map must be a hex map id from 0x00 through 0xBF");
    }
    if (options.world >= 0 && OverworldWorld(value) != options.world) {
      return absl::InvalidArgumentError("--map is outside --world");
    }
    options.only_map = value;
  }
  return options;
}

void WriteGrammarReport(OutputFormatter& formatter, const GrammarReport& report,
                        const std::string& palette_field) {
  formatter.AddField("maps_scanned", report.maps_scanned);
  formatter.AddField("finding_count", static_cast<int>(report.findings.size()));
  if (!palette_field.empty()) {
    formatter.AddField("palette_field", palette_field);
  }
  formatter.BeginArray("findings");
  for (const auto& finding : report.findings) {
    formatter.BeginObject();
    formatter.AddField("kind", finding.kind);
    formatter.AddField("map", HexMap(finding.map_id));
    formatter.AddField("x", finding.x);
    formatter.AddField("y", finding.y);
    formatter.AddField("tile16", HexTile(finding.tile));
    if (finding.neighbor_map >= 0) {
      formatter.AddField("neighbor_map", HexMap(finding.neighbor_map));
      formatter.AddField("neighbor_x", finding.x1);
      formatter.AddField("neighbor_y", finding.y1);
      formatter.AddField("neighbor_tile", HexTile(finding.neighbor_tile));
      formatter.AddField("edge", finding.edge);
    }
    if (finding.slot >= 0) {
      formatter.AddField("slot", finding.slot);
      formatter.AddField("home_sheet", HexByte(finding.home_sheet));
      formatter.AddField("map_sheet", HexByte(finding.here_sheet));
    }
    if (finding.home_palette >= 0) {
      formatter.AddField("home_palette", HexByte(finding.home_palette));
      formatter.AddField("map_palette", HexByte(finding.here_palette));
    }
    if (!finding.detail.empty()) {
      formatter.AddField("detail", finding.detail);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
}

struct LoadedStructure {
  std::vector<MapGrid> maps;
  std::set<uint32_t> page_tiles;
  SheetLeakCatalog catalog;
  std::string palette_field;
};

const zelda3::OverworldBlockset& WorldTiles(zelda3::Overworld& overworld,
                                            int map_id, int* local_map) {
  if (map_id >= zelda3::kSpecialWorldMapIdStart) {
    *local_map = map_id - zelda3::kSpecialWorldMapIdStart;
    return overworld.GetMapTiles(2);
  }
  if (map_id >= zelda3::kDarkWorldMapIdStart) {
    *local_map = map_id - zelda3::kDarkWorldMapIdStart;
    return overworld.GetMapTiles(1);
  }
  *local_map = map_id;
  return overworld.GetMapTiles(0);
}

std::vector<uint16_t> ExtractCells(zelda3::Overworld& overworld, int map_id) {
  int local_map = 0;
  const auto& world = WorldTiles(overworld, map_id, &local_map);
  constexpr int kMapsPerRow = 8;
  const int x0 = (local_map % kMapsPerRow) * kOwMapSide;
  const int y0 = (local_map / kMapsPerRow) * kOwMapSide;
  std::vector<uint16_t> cells(kOwMapCells, 0);
  for (int y = 0; y < kOwMapSide; ++y) {
    for (int x = 0; x < kOwMapSide; ++x) {
      const int wx = x0 + x;
      const int wy = y0 + y;
      if (wx >= 0 && wx < static_cast<int>(world.size()) && wy >= 0 &&
          wy < static_cast<int>(world[static_cast<size_t>(wx)].size())) {
        cells[static_cast<size_t>(y * kOwMapSide + x)] =
            world[static_cast<size_t>(wx)][static_cast<size_t>(wy)];
      }
    }
  }
  return cells;
}

absl::StatusOr<LoadedStructure> LoadStructureMaps(
    Rom* rom, project::YazeProject* project) {
  auto game_data = std::make_unique<zelda3::GameData>();
  zelda3::GameData* game_data_ptr = game_data.get();
  if (auto status = LoadNativeSourceGameData(*rom, project, *game_data);
      !status.ok()) {
    if (project != nullptr) {
      return status;
    }
    zelda3::LoadOptions fallback;
    fallback.load_graphics = false;
    fallback.load_palettes = false;
    fallback.expand_rom = false;
    if (!zelda3::LoadGameData(*rom, *game_data, fallback).ok()) {
      game_data_ptr = nullptr;
    }
  }
  zelda3::Overworld overworld(rom, game_data_ptr);
  RETURN_IF_ERROR(overworld.Load(rom));

  LoadedStructure loaded;
  const int map_count = overworld.materialized_map_count();
  bool any_main_palette = false;
  for (int map_id = 0; map_id < map_count; ++map_id) {
    const auto* map = overworld.overworld_map(map_id);
    if (map != nullptr && map->main_palette() != 0) {
      any_main_palette = true;
    }
  }
  loaded.palette_field = any_main_palette ? "main_palette" : "area_palette";

  loaded.catalog.base.resize(overworld.tiles16().size());
  for (size_t tile = 0; tile < overworld.tiles16().size(); ++tile) {
    loaded.catalog.base[tile] = SlotUseFromTile16(overworld.tiles16()[tile]);
  }
  for (const auto& row : overworld.page_tile16()) {
    loaded.page_tiles.insert(PageTileKey(row.map_id, row.tile_id));
    gfx::Tile16 tile(
        gfx::WordToTileInfo(row.words[0]), gfx::WordToTileInfo(row.words[1]),
        gfx::WordToTileInfo(row.words[2]), gfx::WordToTileInfo(row.words[3]));
    SheetLeakCatalog::Override override;
    override.map_id = row.map_id;
    override.tile_id = row.tile_id;
    override.use = SlotUseFromTile16(tile);
    loaded.catalog.page_overrides.push_back(std::move(override));
  }

  loaded.maps.reserve(static_cast<size_t>(std::max(map_count, 0)));
  for (int map_id = 0; map_id < map_count; ++map_id) {
    MapGrid grid;
    grid.map_id = map_id;
    grid.cells = ExtractCells(overworld, map_id);
    if (const auto* map = overworld.overworld_map(map_id); map != nullptr) {
      const auto* source = map;
      if (map->parent() != map_id) {
        if (const auto* parent = overworld.overworld_map(map->parent())) {
          source = parent;
        }
      }
      for (int slot = 0; slot < 8; ++slot) {
        grid.static_graphics[static_cast<size_t>(slot)] =
            source->static_graphics(slot);
      }
      grid.area_palette =
          any_main_palette ? source->main_palette() : source->area_palette();
    }
    loaded.maps.push_back(std::move(grid));
  }
  return loaded;
}

CommandHandler::Descriptor DescribeAudit(const CommandHandler& handler,
                                         std::string summary) {
  CommandHandler::Descriptor descriptor;
  descriptor.display_name = handler.GetName();
  descriptor.summary = std::move(summary);
  descriptor.entries = {
      {"--map", "Hex map id. Limits findings to that screen.", ""},
      {"--world", "light, dark, special, or all", "all"},
      {"--format", "json or text", "json"},
  };
  return descriptor;
}

}  // namespace

GrammarReport AuditSkyCliffRim(const std::vector<MapGrid>& maps,
                               const std::set<uint32_t>& page_tiles,
                               const GrammarOptions& options) {
  GrammarReport report;
  report.maps_scanned = CountScanned(maps, options);
  for (const auto& map : maps) {
    if (!InWorld(map, options) || !ValidGrid(map) ||
        !KeepMap(options, map.map_id)) {
      continue;
    }
    for (int y = 0; y < kOwMapSide; ++y) {
      for (int x = 0; x < kOwMapSide; ++x) {
        const uint16_t tile = At(map, x, y);
        if (tile == 0) {
          continue;
        }
        const uint16_t north = At(map, x, y - 1);
        const uint16_t south = At(map, x, y + 1);
        const bool north_ok = y > 0;
        const bool south_ok = y + 1 < kOwMapSide;
        if (IsFlatFill(tile) && north_ok && south_ok && north == kSkyCap &&
            IsRim(south)) {
          GrammarFinding finding;
          finding.kind = "rim_interrupted";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.detail = absl::StrFormat("north %s south %s", HexTile(north),
                                           HexTile(south));
          report.findings.push_back(std::move(finding));
        }
        if (tile < kVanillaTile16Limit &&
            !page_tiles.contains(PageTileKey(map.map_id, tile)) &&
            CapPosition(map, x, y)) {
          GrammarFinding finding;
          finding.kind = "orphan_vanilla";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.detail = absl::StrFormat(
              "vanilla %s has no page_tile16 row above the rim", HexTile(tile));
          report.findings.push_back(std::move(finding));
        }
      }
    }
  }
  SortFindings(&report.findings);
  return report;
}

GrammarReport AuditWaterfallAnatomy(const std::vector<MapGrid>& maps,
                                    const GrammarOptions& options) {
  GrammarReport report;
  report.maps_scanned = CountScanned(maps, options);
  for (const auto& map : maps) {
    if (!InWorld(map, options) || !ValidGrid(map) ||
        !KeepMap(options, map.map_id)) {
      continue;
    }
    for (int y = 0; y < kOwMapSide; ++y) {
      for (int x = 0; x < kOwMapSide; ++x) {
        const uint16_t tile = At(map, x, y);
        if (IsFallBody(tile) && y > 0 && IsOpenWater(At(map, x, y - 1))) {
          GrammarFinding finding;
          finding.kind = "crestless_top";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.detail = absl::StrFormat(
              "body %s is directly south of open water %s; crest %s is absent",
              HexTile(tile), HexTile(At(map, x, y - 1)), HexTile(kFallCrest));
          report.findings.push_back(std::move(finding));
        }
        if (IsSplash(tile) && y > 0 && IsDryCliff(At(map, x, y - 1))) {
          GrammarFinding finding;
          finding.kind = "dry_cliff_splash";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.detail =
              absl::StrFormat("splash %s sits under dry cliff %s",
                              HexTile(tile), HexTile(At(map, x, y - 1)));
          report.findings.push_back(std::move(finding));
        }
      }
    }
    for (int x = 0; x < kOwMapSide; ++x) {
      int y = 0;
      while (y < kOwMapSide) {
        if (!IsColumnTile(At(map, x, y))) {
          ++y;
          continue;
        }
        const int y0 = y;
        bool has_body = false;
        while (y < kOwMapSide && IsColumnTile(At(map, x, y))) {
          has_body = has_body || IsFallBody(At(map, x, y));
          ++y;
        }
        if (!has_body || y >= kOwMapSide) {
          continue;
        }
        const uint16_t south = At(map, x, y);
        if (south == 0 || IsWaterFamily(south)) {
          continue;
        }
        for (int yy = y0; yy < y; ++yy) {
          GrammarFinding finding;
          finding.kind = "orphan_stub";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = yy;
          finding.tile = At(map, x, yy);
          finding.detail =
              absl::StrFormat("waterfall column ends on dry tile %s at y=%d",
                              HexTile(south), y);
          report.findings.push_back(std::move(finding));
        }
      }
    }
  }
  SortFindings(&report.findings);
  return report;
}

GrammarReport AuditWaterEdgeSilhouette(const std::vector<MapGrid>& maps,
                                       const GrammarOptions& options) {
  GrammarReport report;
  report.maps_scanned = CountScanned(maps, options);
  std::unordered_map<int, const MapGrid*> by_id;
  for (const auto& map : maps) {
    if (InWorld(map, options) && ValidGrid(map)) {
      by_id[map.map_id] = &map;
    }
  }

  for (const auto& map : maps) {
    if (!InWorld(map, options) || !ValidGrid(map)) {
      continue;
    }
    if (KeepMap(options, map.map_id)) {
      for (int y = 0; y < kOwMapSide; ++y) {
        for (int x = 0; x < kOwMapSide; ++x) {
          const uint16_t tile = At(map, x, y);
          const bool speckle_tile = tile == kSouthWave ||
                                    tile == kWaterSpeckleA ||
                                    tile == kWaterSpeckleB;
          if (tile == kSouthWave) {
            uint16_t north = 0;
            uint16_t south = 0;
            const bool has_north = Cell(map, x, y - 1, &north);
            const bool has_south = Cell(map, x, y + 1, &south);
            if (has_north && has_south && north == kWaveNorth &&
                south == kWaveSouth) {
              continue;
            }
            if (SurroundedBy(map, x, y, kOpenWaterA)) {
              GrammarFinding finding;
              finding.kind = "speckle";
              finding.map_id = map.map_id;
              finding.x = x;
              finding.y = y;
              finding.tile = tile;
              finding.detail = "lone 0x2F6 surrounded by 0x2C3";
              report.findings.push_back(std::move(finding));
              continue;
            }
            // A missing north or south neighbor is a screen edge. The seam
            // check reports that mismatch; it is not an interior staircase.
            if (has_north && has_south) {
              GrammarFinding finding;
              finding.kind = "diagonal_staircase";
              finding.map_id = map.map_id;
              finding.x = x;
              finding.y = y;
              finding.tile = tile;
              finding.detail =
                  "0x2F6 is the south wave only when north is 0x2BC and south "
                  "is 0x2C3";
              report.findings.push_back(std::move(finding));
            }
            continue;
          }
          if (speckle_tile && SurroundedBy(map, x, y, kOpenWaterA)) {
            GrammarFinding finding;
            finding.kind = "speckle";
            finding.map_id = map.map_id;
            finding.x = x;
            finding.y = y;
            finding.tile = tile;
            finding.detail =
                absl::StrFormat("%s surrounded by 0x2C3", HexTile(tile));
            report.findings.push_back(std::move(finding));
          }
        }
      }
    }

    auto seam = [&](int neighbor_id, const char* edge, int ax, int ay, int bx,
                    int by) {
      const auto it = by_id.find(neighbor_id);
      if (it == by_id.end()) {
        return;
      }
      if (!KeepMap(options, map.map_id) && !KeepMap(options, neighbor_id)) {
        return;
      }
      const uint16_t here = At(map, ax, ay);
      const uint16_t there = At(*it->second, bx, by);
      if (here == there || (!IsWaterEdge(here) && !IsWaterEdge(there))) {
        return;
      }
      GrammarFinding finding;
      finding.kind = "seam_mismatch";
      finding.map_id = map.map_id;
      finding.x = ax;
      finding.y = ay;
      finding.tile = here;
      finding.neighbor_map = neighbor_id;
      finding.neighbor_tile = there;
      finding.x1 = bx;
      finding.y1 = by;
      finding.edge = edge;
      finding.detail =
          absl::StrFormat("%s %s %s vs %s %s", HexMap(map.map_id), edge,
                          HexTile(here), HexMap(neighbor_id), HexTile(there));
      report.findings.push_back(std::move(finding));
    };

    const int row = map.map_id & 0x3F;
    if (row < 0x38) {
      const int south = map.map_id + 8;
      if ((south & ~0x3F) == (map.map_id & ~0x3F) && map.map_id < south) {
        for (int x = 0; x < kOwMapSide; ++x) {
          seam(south, "south", x, kOwMapSide - 1, x, 0);
        }
      }
    }
    if ((map.map_id & 7) != 7) {
      const int east = map.map_id + 1;
      if ((east & ~0x3F) == (map.map_id & ~0x3F)) {
        for (int y = 0; y < kOwMapSide; ++y) {
          seam(east, "east", kOwMapSide - 1, y, 0, y);
        }
      }
    }
  }
  SortFindings(&report.findings);
  return report;
}

GrammarReport AuditSheetContextLeaks(const std::vector<MapGrid>& maps,
                                     const SheetLeakCatalog& catalog,
                                     const GrammarOptions& options) {
  GrammarReport report;
  report.maps_scanned = CountScanned(maps, options);
  std::unordered_map<uint16_t, std::array<std::unordered_map<int, int>, 8>>
      sheet_votes;
  std::unordered_map<uint16_t, std::unordered_map<int, int>> palette_votes;

  for (const auto& map : maps) {
    if (!InWorld(map, options) || !ValidGrid(map)) {
      continue;
    }
    std::unordered_map<uint16_t, int> counts;
    for (uint16_t tile : map.cells) {
      if (tile != 0) {
        ++counts[tile];
      }
    }
    for (const auto& [tile, count] : counts) {
      const SlotUse* use = UseFor(catalog, map.map_id, tile);
      if (use == nullptr || use->mask == 0) {
        continue;
      }
      palette_votes[tile][map.area_palette] += count;
      for (int slot = 0; slot < 8; ++slot) {
        if ((use->mask & (1u << slot)) == 0) {
          continue;
        }
        sheet_votes[tile][static_cast<size_t>(slot)]
                   [map.static_graphics[static_cast<size_t>(slot)]] += count;
      }
    }
  }

  struct Home {
    std::optional<int> palette;
    std::array<std::optional<int>, 8> sheet;
  };
  std::unordered_map<uint16_t, Home> homes;
  for (const auto& [tile, votes] : palette_votes) {
    Home home;
    home.palette = StrictMode(votes);
    const auto sheets = sheet_votes.find(tile);
    if (sheets != sheet_votes.end()) {
      for (int slot = 0; slot < 8; ++slot) {
        home.sheet[static_cast<size_t>(slot)] =
            StrictMode(sheets->second[static_cast<size_t>(slot)]);
      }
    }
    homes.emplace(tile, std::move(home));
  }

  for (const auto& map : maps) {
    if (!InWorld(map, options) || !ValidGrid(map) ||
        !KeepMap(options, map.map_id)) {
      continue;
    }
    for (int y = 0; y < kOwMapSide; ++y) {
      for (int x = 0; x < kOwMapSide; ++x) {
        const uint16_t tile = At(map, x, y);
        if (tile == 0) {
          continue;
        }
        const auto home_it = homes.find(tile);
        const SlotUse* use = UseFor(catalog, map.map_id, tile);
        if (home_it == homes.end() || use == nullptr || use->mask == 0) {
          continue;
        }
        const Home& home = home_it->second;
        const bool palette_mismatch =
            home.palette.has_value() &&
            static_cast<uint8_t>(*home.palette) != map.area_palette;
        bool any_sheet = false;
        for (int slot = 0; slot < 8; ++slot) {
          if ((use->mask & (1u << slot)) == 0) {
            continue;
          }
          const auto& home_sheet = home.sheet[static_cast<size_t>(slot)];
          if (!home_sheet.has_value()) {
            continue;
          }
          const int here = map.static_graphics[static_cast<size_t>(slot)];
          if (here == *home_sheet) {
            continue;
          }
          any_sheet = true;
          GrammarFinding finding;
          finding.kind =
              palette_mismatch ? "sheet_and_palette" : "incompatible_sheet";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.slot = slot;
          finding.home_sheet = *home_sheet;
          finding.here_sheet = here;
          if (home.palette.has_value()) {
            finding.home_palette = *home.palette;
            finding.here_palette = map.area_palette;
          }
          finding.detail = absl::StrFormat(
              "s%d:%s home sheet %s palette %s, map sheet %s palette %s", slot,
              IndexList(use->index_bits[static_cast<size_t>(slot)]),
              HexByte(*home_sheet),
              home.palette.has_value() ? HexByte(*home.palette) : "?",
              HexByte(here), HexByte(map.area_palette));
          report.findings.push_back(std::move(finding));
        }
        if (!any_sheet && palette_mismatch && tile >= kVanillaTile16Limit) {
          GrammarFinding finding;
          finding.kind = "incompatible_palette";
          finding.map_id = map.map_id;
          finding.x = x;
          finding.y = y;
          finding.tile = tile;
          finding.home_palette = *home.palette;
          finding.here_palette = map.area_palette;
          finding.detail = absl::StrFormat(
              "expanded tile palette home %s map %s", HexByte(*home.palette),
              HexByte(map.area_palette));
          report.findings.push_back(std::move(finding));
        }
      }
    }
  }
  SortFindings(&report.findings);
  return report;
}

CommandHandler::Descriptor OverworldSkyCliffRimCommandHandler::Describe()
    const {
  return DescribeAudit(*this,
                       "Flag sky-cliff rims interrupted by flat fill and "
                       "vanilla tiles left in the cap position without a "
                       "page_tile16 row");
}

absl::Status OverworldSkyCliffRimCommandHandler::ValidateArgs(
    const ArgumentParser& parser) {
  return ParseGrammarOptions(parser).status();
}

absl::Status OverworldSkyCliffRimCommandHandler::Execute(
    Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto options, ParseGrammarOptions(parser));
  ASSIGN_OR_RETURN(const auto loaded, LoadStructureMaps(rom, project_));
  const auto report = AuditSkyCliffRim(loaded.maps, loaded.page_tiles, options);
  WriteGrammarReport(formatter, report, "");
  return absl::OkStatus();
}

CommandHandler::Descriptor OverworldWaterfallAnatomyCommandHandler::Describe()
    const {
  return DescribeAudit(*this,
                       "Flag crestless waterfall tops, columns that end on "
                       "dry ground, and splash tiles under dry cliffs");
}

absl::Status OverworldWaterfallAnatomyCommandHandler::ValidateArgs(
    const ArgumentParser& parser) {
  return ParseGrammarOptions(parser).status();
}

absl::Status OverworldWaterfallAnatomyCommandHandler::Execute(
    Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto options, ParseGrammarOptions(parser));
  ASSIGN_OR_RETURN(const auto loaded, LoadStructureMaps(rom, project_));
  WriteGrammarReport(formatter, AuditWaterfallAnatomy(loaded.maps, options),
                     "");
  return absl::OkStatus();
}

CommandHandler::Descriptor
OverworldWaterEdgeSilhouetteCommandHandler::Describe() const {
  return DescribeAudit(*this,
                       "Flag misused 0x2F6 waves, one-cell water speckles, "
                       "and water-edge mismatches across 32x32 map seams");
}

absl::Status OverworldWaterEdgeSilhouetteCommandHandler::ValidateArgs(
    const ArgumentParser& parser) {
  return ParseGrammarOptions(parser).status();
}

absl::Status OverworldWaterEdgeSilhouetteCommandHandler::Execute(
    Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto options, ParseGrammarOptions(parser));
  ASSIGN_OR_RETURN(const auto loaded, LoadStructureMaps(rom, project_));
  WriteGrammarReport(formatter, AuditWaterEdgeSilhouette(loaded.maps, options),
                     "");
  return absl::OkStatus();
}

CommandHandler::Descriptor OverworldSheetContextLeakCommandHandler::Describe()
    const {
  return DescribeAudit(
      *this,
      "Flag Tile16 cells whose static-graphics sheet or area palette "
      "disagrees with the context that uses the tile most");
}

absl::Status OverworldSheetContextLeakCommandHandler::ValidateArgs(
    const ArgumentParser& parser) {
  return ParseGrammarOptions(parser).status();
}

absl::Status OverworldSheetContextLeakCommandHandler::Execute(
    Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(auto options, ParseGrammarOptions(parser));
  if (!parser.GetString("world").has_value() ||
      parser.GetString("world")->empty()) {
    options.world =
        options.only_map.has_value() ? OverworldWorld(*options.only_map) : 2;
  }
  ASSIGN_OR_RETURN(const auto loaded, LoadStructureMaps(rom, project_));
  WriteGrammarReport(
      formatter, AuditSheetContextLeaks(loaded.maps, loaded.catalog, options),
      loaded.palette_field);
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
