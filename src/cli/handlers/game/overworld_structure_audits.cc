#include "cli/handlers/game/overworld_structure_audits.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "app/gfx/types/snes_tile.h"
#include "cli/handlers/game/overworld_inspect.h"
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

namespace {

constexpr uint8_t kDoorThresholdTileType = 0x27;

bool IsAerialOrPerchedSprite(uint8_t sprite_id) {
  switch (sprite_id) {
    case 0x00:  // Raven
    case 0x01:  // Vulture
    case 0x0A:  // Perched ambient bird/NPC
    case 0x19:  // Poe
    case 0x59:  // Boulder
    case 0xAA:  // Falling rock
    case 0xAC:  // Apple
    case 0xB3:  // Ambient plaque/object
    case 0xF3:  // Overworld swarm/ambient
    case 0xF4:  // Overworld whirlpool/ambient
      return true;
    default:
      return false;
  }
}

bool IsWaterOnlySprite(uint8_t sprite_id) {
  switch (sprite_id) {
    case 0x55:  // Fireball Zora
    case 0x56:  // Walking Zora
    case 0x81:  // Water Bug / Hover
    case 0x82:  // Bubbles
    case 0xA2:  // Deep-water boss (Octoboss)
    case 0xAB:  // Swimming aquatic enemy (Cheep-Cheep / Blooper)
    case 0xBA:  // Whirlpool
    case 0xC0:  // Catfish
      return true;
    default:
      return false;
  }
}

bool IsCoastalSprite(uint8_t sprite_id) {
  switch (sprite_id) {
    case 0xAE:  // Sea Urchin (coastal water or beach)
    case 0xB8:  // Coastal aquatic NPC (shore or water)
    case 0xF0:  // Mermaid / coastal NPC (shore or water)
      return true;
    default:
      return false;
  }
}

bool IsAmphibiousSprite(uint8_t sprite_id) {
  switch (sprite_id) {
    case 0x77:  // Lily pad / Deku flower (valid on walkable ground or water)
      return true;
    default:
      return false;
  }
}

std::string SpriteHabitatName(uint8_t sprite_id) {
  if (IsAerialOrPerchedSprite(sprite_id)) {
    return "aerial_perched";
  }
  if (IsWaterOnlySprite(sprite_id)) {
    return "water_only";
  }
  if (IsCoastalSprite(sprite_id)) {
    return "coastal";
  }
  if (IsAmphibiousSprite(sprite_id)) {
    return "amphibious";
  }
  return "ground";
}

constexpr std::array<const char*, 4> kQuadrantCorners = {"TL", "TR", "BL",
                                                         "BR"};

std::array<uint16_t, 4> Tile8IdsFromTile16(const gfx::Tile16& tile) {
  return {
      static_cast<uint16_t>(tile.tile0_.id_ & 0x3FF),
      static_cast<uint16_t>(tile.tile1_.id_ & 0x3FF),
      static_cast<uint16_t>(tile.tile2_.id_ & 0x3FF),
      static_cast<uint16_t>(tile.tile3_.id_ & 0x3FF),
  };
}

std::array<uint8_t, 4> QuadrantsFromTile16(
    const gfx::Tile16& tile,
    const std::array<uint8_t, zelda3::kNumTileTypes>& tile_types) {
  return {
      tile_types[static_cast<size_t>(tile.tile0_.id_ & 0x1FF)],
      tile_types[static_cast<size_t>(tile.tile1_.id_ & 0x1FF)],
      tile_types[static_cast<size_t>(tile.tile2_.id_ & 0x1FF)],
      tile_types[static_cast<size_t>(tile.tile3_.id_ & 0x1FF)],
  };
}

struct ResolvedQuadrants {
  std::array<uint8_t, 4> types{};
  std::array<uint16_t, 4> tile8_ids{};
  bool has_tile8_ids = false;
};

ResolvedQuadrants ResolveQuadrants(const Tile16CollisionCatalog& catalog,
                                   int map_id, uint16_t tile_id) {
  ResolvedQuadrants out;
  bool found = false;
  for (auto it = catalog.page_overrides.rbegin();
       it != catalog.page_overrides.rend(); ++it) {
    if (it->map_id == map_id && it->tile_id == tile_id) {
      out.types = it->quadrants;
      out.tile8_ids = it->tile8_ids;
      out.has_tile8_ids = it->has_tile8_ids;
      found = true;
      break;
    }
  }
  if (!found) {
    const Tile16CollisionBank* bank = &catalog;
    if (auto it = catalog.world_banks.find(OverworldWorld(map_id));
        it != catalog.world_banks.end()) {
      bank = &it->second;
    }
    if (tile_id < bank->base_quadrants.size()) {
      out.types = bank->base_quadrants[tile_id];
      if (tile_id < bank->base_tile8_ids.size()) {
        out.tile8_ids = bank->base_tile8_ids[tile_id];
        out.has_tile8_ids = true;
      }
    }
  }
  if (out.has_tile8_ids) {
    const auto table_it = catalog.map_tile_types.find(map_id);
    if (table_it != catalog.map_tile_types.end()) {
      for (int i = 0; i < 4; ++i) {
        out.types[static_cast<size_t>(i)] =
            table_it->second[static_cast<size_t>(
                out.tile8_ids[static_cast<size_t>(i)] & 0x1FF)];
      }
    }
  }
  return out;
}

std::string FormatMismatchSummary(
    const std::vector<QuadrantTile8Mismatch>& mismatches) {
  if (mismatches.empty()) {
    return "";
  }
  std::string text;
  for (size_t i = 0; i < mismatches.size(); ++i) {
    if (i > 0) {
      text += ", ";
    }
    const auto& m = mismatches[i];
    if (m.has_tile8_id) {
      text +=
          absl::StrFormat("%s=0x%03X[0x%02X:%s]", m.corner, m.tile8_id,
                          m.tile_type, TileTerrainClassName(m.terrain_class));
    } else {
      text += absl::StrFormat("%s[0x%02X:%s]", m.corner, m.tile_type,
                              TileTerrainClassName(m.terrain_class));
    }
  }
  return text;
}

int PhysicalScreenForAreaTile(int parent_map, int area_x, int area_y) {
  return parent_map + (area_y >= kOwMapSide ? 8 : 0) +
         (area_x >= kOwMapSide ? 1 : 0);
}

bool LookupAreaTile(const std::unordered_map<int, const MapGrid*>& by_id,
                    int parent_map, int area_x, int area_y, int* out_screen,
                    uint16_t* out_tile) {
  const int screen = PhysicalScreenForAreaTile(parent_map, area_x, area_y);
  const auto it = by_id.find(screen);
  if (it == by_id.end() || !ValidGrid(*it->second)) {
    return false;
  }
  const int lx = area_x % kOwMapSide;
  const int ly = area_y % kOwMapSide;
  if (!Cell(*it->second, lx, ly, out_tile)) {
    return false;
  }
  *out_screen = screen;
  return true;
}

absl::StatusOr<PlacementAuditOptions> ParsePlacementAuditOptions(
    const ArgumentParser& parser) {
  ASSIGN_OR_RETURN(const GrammarOptions base, ParseGrammarOptions(parser));
  PlacementAuditOptions options;
  options.world = base.world;
  options.only_map = base.only_map;
  options.include_ok = parser.HasFlag("include-ok");

  if (const auto phase_str = parser.GetString("phase");
      phase_str.has_value() && !phase_str->empty()) {
    int phase = -1;
    if (!absl::SimpleAtoi(*phase_str, &phase) || phase < 0 || phase > 2) {
      return absl::InvalidArgumentError("--phase must be 0, 1, or 2");
    }
    options.phase = phase;
  }
  if (const auto sprite_str = parser.GetString("sprite");
      sprite_str.has_value() && !sprite_str->empty()) {
    int sprite_val = -1;
    if (!util::ParseHexString(*sprite_str, &sprite_val) || sprite_val < 0 ||
        sprite_val > 0xFF) {
      return absl::InvalidArgumentError(
          "--sprite must be a hex byte from 0x00 through 0xFF");
    }
    options.sprite_id = static_cast<uint8_t>(sprite_val);
  }
  return options;
}

}  // namespace

TileTerrainClass ClassifyOverworldTileType(uint8_t tile_type) {
  if (tile_type == 0x20) {
    return TileTerrainClass::kPit;
  }
  if (tile_type == 0x08 || tile_type == 0x4B ||
      (tile_type >= 0x68 && tile_type <= 0x6F) || tile_type == 0x80) {
    return TileTerrainClass::kDeepWater;
  }
  if (tile_type == 0x09) {
    return TileTerrainClass::kShallowWater;
  }
  if (tile_type >= 0x28 && tile_type <= 0x2F) {
    return TileTerrainClass::kLedge;
  }
  if (tile_type >= 0x50 && tile_type <= 0x57) {
    return TileTerrainClass::kInteractive;
  }
  if ((tile_type >= 0x30 && tile_type <= 0x3F) ||
      (tile_type >= 0x14 && tile_type <= 0x17) ||
      (tile_type >= 0x21 && tile_type <= 0x26) || tile_type == 0x00 ||
      tile_type == 0x05 || tile_type == 0x06 || tile_type == 0x07 ||
      tile_type == 0x0E || tile_type == 0x0F || tile_type == 0x40 ||
      tile_type == 0x46 || tile_type == 0x48 || tile_type == 0x4A ||
      tile_type == 0x4F || tile_type == 0x64 || tile_type == 0x65) {
    return TileTerrainClass::kWalkable;
  }
  return TileTerrainClass::kSolid;
}

const char* TileTerrainClassName(TileTerrainClass terrain_class) {
  switch (terrain_class) {
    case TileTerrainClass::kWalkable:
      return "walkable";
    case TileTerrainClass::kShallowWater:
      return "shallow_water";
    case TileTerrainClass::kDeepWater:
      return "deep_water";
    case TileTerrainClass::kLedge:
      return "ledge";
    case TileTerrainClass::kPit:
      return "pit";
    case TileTerrainClass::kInteractive:
      return "interactive";
    case TileTerrainClass::kSolid:
      return "solid";
  }
  return "solid";
}

std::optional<std::string> DescribeTile16TypeAnomaly(
    const std::array<TileTerrainClass, 4>& classes,
    const std::array<uint8_t, 4>& types,
    const std::array<uint16_t, 4>* tile8_ids) {
  int n_solid = 0;
  int n_walkable = 0;
  int n_deep = 0;
  int n_pit = 0;
  bool has_door = false;
  for (int i = 0; i < 4; ++i) {
    if (types[static_cast<size_t>(i)] == kDoorThresholdTileType) {
      has_door = true;
    }
    switch (classes[static_cast<size_t>(i)]) {
      case TileTerrainClass::kSolid:
        ++n_solid;
        break;
      case TileTerrainClass::kWalkable:
        ++n_walkable;
        break;
      case TileTerrainClass::kDeepWater:
        ++n_deep;
        break;
      case TileTerrainClass::kPit:
        ++n_pit;
        break;
      default:
        break;
    }
  }

  auto describe_quad = [&](int q) {
    if (tile8_ids != nullptr) {
      return absl::StrFormat(
          "%s=0x%03X[0x%02X:%s]", kQuadrantCorners[static_cast<size_t>(q)],
          (*tile8_ids)[static_cast<size_t>(q)], types[static_cast<size_t>(q)],
          TileTerrainClassName(classes[static_cast<size_t>(q)]));
    }
    return absl::StrFormat(
        "%s[0x%02X:%s]", kQuadrantCorners[static_cast<size_t>(q)],
        types[static_cast<size_t>(q)],
        TileTerrainClassName(classes[static_cast<size_t>(q)]));
  };

  if (!has_door && n_solid == 3 && n_walkable == 1) {
    for (int i = 0; i < 4; ++i) {
      if (classes[static_cast<size_t>(i)] == TileTerrainClass::kWalkable) {
        return absl::StrFormat("3/4 solid with stray walkable quadrant %s",
                               describe_quad(i));
      }
    }
  }
  if (!has_door && n_deep > 0 && n_solid > 0 && n_walkable > 0) {
    std::string walk_quads;
    for (int i = 0; i < 4; ++i) {
      if (classes[static_cast<size_t>(i)] == TileTerrainClass::kWalkable) {
        if (!walk_quads.empty())
          walk_quads += ", ";
        walk_quads += describe_quad(i);
      }
    }
    return absl::StrFormat(
        "mixes deep_water, solid, and walkable quadrants (%s)", walk_quads);
  }
  if (n_pit > 0 && n_pit < 4) {
    return absl::StrFormat("partial pit (%d/4 pit quadrants)", n_pit);
  }
  return std::nullopt;
}

PlacementAuditReport AuditSpritePlacements(
    const std::vector<MapGrid>& maps, const Tile16CollisionCatalog& catalog,
    const std::vector<SpritePlacementInput>& sprites,
    const PlacementAuditOptions& options) {
  PlacementAuditReport report;
  std::unordered_map<int, const MapGrid*> by_id;
  for (const auto& map : maps) {
    if (!ValidGrid(map)) {
      continue;
    }
    by_id[map.map_id] = &map;
    if ((options.world < 0 || OverworldWorld(map.map_id) == options.world) &&
        (!options.only_map.has_value() || *options.only_map == map.map_id)) {
      ++report.maps_scanned;
    }
  }

  for (const auto& sp : sprites) {
    if (options.world >= 0 && OverworldWorld(sp.parent_map) != options.world) {
      continue;
    }
    if (options.phase.has_value() && sp.phase != *options.phase) {
      continue;
    }
    if (options.sprite_id.has_value() && sp.sprite_id != *options.sprite_id) {
      continue;
    }

    const bool oob =
        sp.area_x < 0 || sp.area_y < 0 || sp.area_x >= sp.area_width ||
        sp.area_y >= sp.area_height || sp.area_x >= 64 || sp.area_y >= 64;
    const int phys_map =
        oob ? sp.parent_map
            : PhysicalScreenForAreaTile(sp.parent_map, sp.area_x, sp.area_y);
    if (options.only_map.has_value() && *options.only_map != phys_map &&
        *options.only_map != sp.parent_map) {
      continue;
    }

    ++report.placements_scanned;

    PlacementFinding finding;
    finding.parent_map = sp.parent_map;
    finding.map_id = phys_map;
    finding.phase = sp.phase;
    finding.list_index = sp.list_index;
    finding.x = sp.area_x;
    finding.y = sp.area_y;
    finding.local_x = sp.area_x >= 0 ? (sp.area_x % kOwMapSide) : sp.area_x;
    finding.local_y = sp.area_y >= 0 ? (sp.area_y % kOwMapSide) : sp.area_y;
    finding.sprite_id = sp.sprite_id;
    finding.habitat = SpriteHabitatName(sp.sprite_id);

    if (oob) {
      finding.severity = "error";
      finding.kind = "oob";
      finding.detail =
          absl::StrFormat("sprite %s at (%d,%d) is outside %dx%d area %s",
                          HexByte(sp.sprite_id), sp.area_x, sp.area_y,
                          sp.area_width, sp.area_height, HexMap(sp.parent_map));
      ++report.error_count;
      report.findings.push_back(std::move(finding));
      continue;
    }

    int screen = phys_map;
    uint16_t tid = 0;
    if (!LookupAreaTile(by_id, sp.parent_map, sp.area_x, sp.area_y, &screen,
                        &tid)) {
      finding.severity = "error";
      finding.kind = "missing_map";
      finding.detail =
          absl::StrFormat("screen %s is not loaded", HexMap(phys_map));
      ++report.error_count;
      report.findings.push_back(std::move(finding));
      continue;
    }

    finding.map_id = screen;
    finding.tile16 = tid;
    finding.has_tile16 = true;
    const ResolvedQuadrants resolved = ResolveQuadrants(catalog, screen, tid);
    finding.quadrant_types = resolved.types;
    finding.quadrant_tile8_ids = resolved.tile8_ids;
    finding.has_quadrant_tile8_ids = resolved.has_tile8_ids;

    int n_solid = 0;
    int n_deep = 0;
    int n_shallow = 0;
    int n_walkable = 0;
    int n_ledge = 0;
    int n_pit = 0;
    int n_interactive = 0;
    bool has_door = false;
    for (int i = 0; i < 4; ++i) {
      const uint8_t tt = finding.quadrant_types[static_cast<size_t>(i)];
      if (tt == kDoorThresholdTileType) {
        has_door = true;
      }
      const TileTerrainClass cls = ClassifyOverworldTileType(tt);
      finding.quadrant_classes[static_cast<size_t>(i)] = cls;
      switch (cls) {
        case TileTerrainClass::kWalkable:
          ++n_walkable;
          break;
        case TileTerrainClass::kShallowWater:
          ++n_shallow;
          break;
        case TileTerrainClass::kDeepWater:
          ++n_deep;
          break;
        case TileTerrainClass::kLedge:
          ++n_ledge;
          break;
        case TileTerrainClass::kPit:
          ++n_pit;
          break;
        case TileTerrainClass::kInteractive:
          ++n_interactive;
          break;
        case TileTerrainClass::kSolid:
          ++n_solid;
          break;
      }
    }
    if (auto anomaly = DescribeTile16TypeAnomaly(
            finding.quadrant_classes, finding.quadrant_types,
            finding.has_quadrant_tile8_ids ? &finding.quadrant_tile8_ids
                                           : nullptr);
        anomaly.has_value()) {
      finding.tile_type_anomaly = *anomaly;
    }

    auto record_mismatches = [&](auto pred) {
      finding.mismatched_quadrants.clear();
      for (int i = 0; i < 4; ++i) {
        const TileTerrainClass cls =
            finding.quadrant_classes[static_cast<size_t>(i)];
        if (!pred(cls)) {
          continue;
        }
        QuadrantTile8Mismatch mm;
        mm.quadrant = i;
        mm.corner = kQuadrantCorners[static_cast<size_t>(i)];
        mm.tile8_id = finding.quadrant_tile8_ids[static_cast<size_t>(i)];
        mm.has_tile8_id = finding.has_quadrant_tile8_ids;
        mm.tile_type = finding.quadrant_types[static_cast<size_t>(i)];
        mm.terrain_class = cls;
        finding.mismatched_quadrants.push_back(std::move(mm));
      }
    };

    constexpr int kDx[4] = {0, 0, -1, 1};
    constexpr int kDy[4] = {-1, 1, 0, 0};
    for (int dir = 0; dir < 4; ++dir) {
      const int nx = sp.area_x + kDx[dir];
      const int ny = sp.area_y + kDy[dir];
      if (nx < 0 || ny < 0 || nx >= sp.area_width || ny >= sp.area_height) {
        continue;
      }
      int n_screen = 0;
      uint16_t n_tid = 0;
      if (!LookupAreaTile(by_id, sp.parent_map, nx, ny, &n_screen, &n_tid)) {
        continue;
      }
      const auto n_quads = ResolveQuadrants(catalog, n_screen, n_tid).types;
      bool has_passable = false;
      bool has_pit = false;
      for (uint8_t ntt : n_quads) {
        const TileTerrainClass ncls = ClassifyOverworldTileType(ntt);
        if (ncls == TileTerrainClass::kWalkable ||
            ncls == TileTerrainClass::kShallowWater) {
          has_passable = true;
        }
        if (ncls == TileTerrainClass::kPit) {
          has_pit = true;
        }
      }
      if (has_passable && !has_pit) {
        ++finding.walkable_neighbors;
      }
    }

    finding.severity = "ok";
    finding.kind = "ok";
    if (finding.habitat == "aerial_perched") {
      // Exempt from ground-collision checks once verified in-bounds.
    } else if (finding.habitat == "water_only") {
      if (n_deep + n_shallow == 0) {
        record_mismatches([](TileTerrainClass cls) {
          return cls != TileTerrainClass::kDeepWater &&
                 cls != TileTerrainClass::kShallowWater;
        });
        finding.severity = "error";
        finding.kind = "water_required";
        finding.detail = absl::StrFormat(
            "water-only sprite %s placed on dry tile %s (%s)",
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      }
    } else if (finding.habitat == "coastal" ||
               finding.habitat == "amphibious") {
      if (n_pit > 0) {
        record_mismatches(
            [](TileTerrainClass cls) { return cls == TileTerrainClass::kPit; });
        finding.severity = "error";
        finding.kind = "pit";
        finding.detail = absl::StrFormat(
            "%s sprite %s stands on pit tile %s (%s)", finding.habitat,
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_ledge > 0) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kLedge;
        });
        finding.severity = "error";
        finding.kind = "ledge";
        finding.detail = absl::StrFormat(
            "%s sprite %s stands on ledge tile %s (%s)", finding.habitat,
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (!has_door && n_solid >= 3) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kSolid;
        });
        finding.severity = "error";
        finding.kind = "solid_embedded";
        finding.detail = absl::StrFormat(
            "%s sprite %s embedded in solid tile %s (%d/4 solid; %s)",
            finding.habitat, HexByte(sp.sprite_id), HexTile(tid), n_solid,
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (!has_door && n_solid > 0) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kSolid;
        });
        finding.severity = "warning";
        finding.kind = "solid_edge";
        finding.detail = absl::StrFormat(
            "%s sprite %s clips solid tile edge %s (%d/4 solid; %s)",
            finding.habitat, HexByte(sp.sprite_id), HexTile(tid), n_solid,
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_interactive >= 2) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kInteractive;
        });
        finding.severity = "warning";
        finding.kind = "interactive_blocker";
        finding.detail = absl::StrFormat(
            "%s sprite %s overlaps interactive blocker tile %s (%s)",
            finding.habitat, HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      }
    } else {
      if (n_pit > 0) {
        record_mismatches(
            [](TileTerrainClass cls) { return cls == TileTerrainClass::kPit; });
        finding.severity = "error";
        finding.kind = "pit";
        finding.detail = absl::StrFormat(
            "ground sprite %s stands on pit tile %s (%s)",
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_ledge > 0) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kLedge;
        });
        finding.severity = "error";
        finding.kind = "ledge";
        finding.detail = absl::StrFormat(
            "ground sprite %s stands on ledge tile %s (%s)",
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (!has_door && n_solid >= 3) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kSolid;
        });
        finding.severity = "error";
        finding.kind = "solid_embedded";
        finding.detail = absl::StrFormat(
            "ground sprite %s embedded in solid tile %s (%d/4 solid; %s)",
            HexByte(sp.sprite_id), HexTile(tid), n_solid,
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_deep >= 2 || (n_deep >= 1 && n_walkable == 0)) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kDeepWater;
        });
        finding.severity = "error";
        finding.kind = "deep_water";
        finding.detail = absl::StrFormat(
            "ground sprite %s placed on deep-water tile %s (%s)",
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (!has_door && n_solid > 0) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kSolid;
        });
        finding.severity = "warning";
        finding.kind = "solid_edge";
        finding.detail = absl::StrFormat(
            "ground sprite %s clips solid tile edge %s (%d/4 solid; %s)",
            HexByte(sp.sprite_id), HexTile(tid), n_solid,
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_interactive >= 2) {
        record_mismatches([](TileTerrainClass cls) {
          return cls == TileTerrainClass::kInteractive;
        });
        finding.severity = "warning";
        finding.kind = "interactive_blocker";
        finding.detail = absl::StrFormat(
            "ground sprite %s overlaps interactive blocker tile %s (%s)",
            HexByte(sp.sprite_id), HexTile(tid),
            FormatMismatchSummary(finding.mismatched_quadrants));
      } else if (n_walkable > 0 && finding.walkable_neighbors == 0) {
        finding.severity = "warning";
        finding.kind = "trapped";
        finding.detail = absl::StrFormat(
            "ground sprite %s sits on isolated tile %s with 0 walkable "
            "neighbors",
            HexByte(sp.sprite_id), HexTile(tid));
      }
    }
    if (!finding.tile_type_anomaly.empty() && finding.severity != "ok") {
      finding.detail +=
          absl::StrFormat("; tile-type anomaly: %s", finding.tile_type_anomaly);
    }

    if (finding.severity == "error") {
      ++report.error_count;
      report.findings.push_back(std::move(finding));
    } else if (finding.severity == "warning") {
      ++report.warning_count;
      report.findings.push_back(std::move(finding));
    } else {
      ++report.ok_count;
      if (options.include_ok) {
        report.findings.push_back(std::move(finding));
      }
    }
  }

  std::sort(report.findings.begin(), report.findings.end(),
            [](const PlacementFinding& a, const PlacementFinding& b) {
              if (a.map_id != b.map_id)
                return a.map_id < b.map_id;
              if (a.phase != b.phase)
                return a.phase < b.phase;
              if (a.y != b.y)
                return a.y < b.y;
              if (a.x != b.x)
                return a.x < b.x;
              return a.sprite_id < b.sprite_id;
            });
  return report;
}

CommandHandler::Descriptor OverworldPlacementAuditCommandHandler::Describe()
    const {
  CommandHandler::Descriptor descriptor;
  descriptor.display_name = GetName();
  descriptor.summary =
      "Audit overworld and special-overworld sprite placements across phases "
      "0/1/2 against underlying Tile16 4-quadrant collision types";
  descriptor.entries = {
      {"--map", "Hex map id (0x00..0xBF). Limits audit to that screen/area.",
       ""},
      {"--world", "light, dark, special, or all", "all"},
      {"--phase", "Optional game-state sprite phase (0, 1, or 2)", ""},
      {"--sprite", "Optional hex sprite id filter (0x00..0xFF)", ""},
      {"--include-ok", "Include valid placements in findings array", "false"},
      {"--format", "json or text", "json"},
  };
  return descriptor;
}

absl::Status OverworldPlacementAuditCommandHandler::ValidateArgs(
    const ArgumentParser& parser) {
  return ParsePlacementAuditOptions(parser).status();
}

absl::StatusOr<PlacementAuditReport> RunOverworldPlacementAudit(
    zelda3::Overworld& overworld, const PlacementAuditOptions& options) {
  const auto tile_types = overworld.all_tiles_types();
  Tile16CollisionCatalog catalog;
  auto fill_bank = [&](Tile16CollisionBank& bank, int world) {
    const auto& defs = overworld.tiles16_for_world(world);
    bank.base_quadrants.reserve(defs.size());
    bank.base_tile8_ids.reserve(defs.size());
    for (const auto& def : defs) {
      bank.base_quadrants.push_back(QuadrantsFromTile16(def, tile_types));
      bank.base_tile8_ids.push_back(Tile8IdsFromTile16(def));
    }
  };
  fill_bank(catalog, 0);
  for (int world : {1, 2}) {
    if (overworld.HasDedicatedWorldTile16(world))
      fill_bank(catalog.world_banks[world], world);
  }
  for (const auto& row : overworld.page_tile16()) {
    gfx::Tile16 tile(
        gfx::WordToTileInfo(row.words[0]), gfx::WordToTileInfo(row.words[1]),
        gfx::WordToTileInfo(row.words[2]), gfx::WordToTileInfo(row.words[3]));
    Tile16CollisionCatalog::Override ov;
    ov.map_id = row.map_id;
    ov.tile_id = row.tile_id;
    ov.quadrants = QuadrantsFromTile16(tile, tile_types);
    ov.tile8_ids = Tile8IdsFromTile16(tile);
    ov.has_tile8_ids = true;
    catalog.page_overrides.push_back(std::move(ov));
  }

  // A filtered child screen can still have neighbors across the page edge.
  auto area = options.only_map;
  if (area) {
    if (const auto* map = overworld.overworld_map(*area); map != nullptr)
      area = map->parent();
  }
  const int map_count = overworld.materialized_map_count();
  std::vector<MapGrid> maps;
  maps.reserve(static_cast<size_t>(std::max(map_count, 0)));
  for (int map_id = 0; map_id < map_count; ++map_id) {
    MapGrid grid;
    grid.map_id = map_id;
    grid.cells = ExtractCells(overworld, map_id);
    maps.push_back(std::move(grid));
    if ((options.world < 0 || OverworldWorld(map_id) == options.world) &&
        (!area || *area == map_id ||
         (overworld.overworld_map(map_id) != nullptr &&
          overworld.overworld_map(map_id)->parent() == *area))) {
      if (auto per_map_types = overworld.GetTile8CollisionTypes(map_id);
          per_map_types.ok()) {
        catalog.map_tile_types[map_id] = *per_map_types;
      }
    }
  }

  overworld::SpriteQuery query;
  if (options.world >= 0) {
    query.world = options.world;
  }
  if (options.phase.has_value()) {
    query.phase = *options.phase;
  }
  if (options.sprite_id.has_value()) {
    query.sprite_id = *options.sprite_id;
  }
  if (area)
    query.map_id = *area;

  ASSIGN_OR_RETURN(const auto sprites,
                   overworld::CollectOverworldSprites(overworld, query));

  std::vector<SpritePlacementInput> inputs;
  inputs.reserve(sprites.size());
  for (const auto& sp : sprites) {
    SpritePlacementInput in;
    in.parent_map = sp.map_id;
    in.phase = sp.phase;
    in.list_index = sp.list_index;
    in.area_x = sp.local_x;
    in.area_y = sp.local_y;
    in.sprite_id = sp.sprite_id;
    if (const auto* parent = overworld.overworld_map(sp.map_id);
        parent != nullptr) {
      const auto [cols, rows] = overworld::AreaScreenSpan(*parent);
      in.area_width = cols * kOwMapSide;
      in.area_height = rows * kOwMapSide;
    }
    inputs.push_back(std::move(in));
  }

  return AuditSpritePlacements(maps, catalog, inputs, options);
}

absl::Status OverworldPlacementAuditCommandHandler::Execute(
    Rom* rom, const ArgumentParser& parser, OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto options, ParsePlacementAuditOptions(parser));

  auto game_data = std::make_unique<zelda3::GameData>();
  zelda3::GameData* game_data_ptr = game_data.get();
  if (auto status = LoadNativeSourceGameData(*rom, project_, *game_data);
      !status.ok()) {
    if (project_ != nullptr) {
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

  ASSIGN_OR_RETURN(const PlacementAuditReport report,
                   RunOverworldPlacementAudit(overworld, options));

  formatter.AddField("maps_scanned", report.maps_scanned);
  formatter.AddField("placements_scanned", report.placements_scanned);
  formatter.AddField("ok_count", report.ok_count);
  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("finding_count", static_cast<int>(report.findings.size()));
  formatter.BeginArray("findings");
  for (const auto& f : report.findings) {
    formatter.BeginObject();
    formatter.AddField("severity", f.severity);
    formatter.AddField("kind", f.kind);
    formatter.AddField("parent_map", HexMap(f.parent_map));
    formatter.AddField("map", HexMap(f.map_id));
    formatter.AddField("phase", f.phase);
    formatter.AddField("list_index", f.list_index);
    formatter.AddField("x", f.x);
    formatter.AddField("y", f.y);
    formatter.AddField("local_x", f.local_x);
    formatter.AddField("local_y", f.local_y);
    formatter.AddField("sprite_id", HexByte(f.sprite_id));
    formatter.AddField("habitat", f.habitat);
    if (f.has_tile16) {
      formatter.AddField("tile16", HexTile(f.tile16));
      if (f.has_quadrant_tile8_ids) {
        formatter.BeginArray("quadrant_tile8_ids");
        for (uint16_t t8 : f.quadrant_tile8_ids) {
          formatter.AddArrayItem(absl::StrFormat("0x%03X", t8));
        }
        formatter.EndArray();
      }
      formatter.BeginArray("quadrant_types");
      for (uint8_t tt : f.quadrant_types) {
        formatter.AddArrayItem(HexByte(tt));
      }
      formatter.EndArray();
      formatter.BeginArray("quadrant_classes");
      for (TileTerrainClass cls : f.quadrant_classes) {
        formatter.AddArrayItem(TileTerrainClassName(cls));
      }
      formatter.EndArray();
      if (!f.mismatched_quadrants.empty()) {
        formatter.BeginArray("mismatched_quadrants");
        for (const auto& m : f.mismatched_quadrants) {
          formatter.BeginObject();
          formatter.AddField("quadrant", m.quadrant);
          formatter.AddField("corner", m.corner);
          if (m.has_tile8_id) {
            formatter.AddField("tile8", absl::StrFormat("0x%03X", m.tile8_id));
          }
          formatter.AddField("tile_type", HexByte(m.tile_type));
          formatter.AddField("terrain_class",
                             TileTerrainClassName(m.terrain_class));
          formatter.EndObject();
        }
        formatter.EndArray();
      }
      if (!f.tile_type_anomaly.empty()) {
        formatter.AddField("tile_type_anomaly", f.tile_type_anomaly);
      }
    }
    formatter.AddField("walkable_neighbors", f.walkable_neighbors);
    if (!f.detail.empty()) {
      formatter.AddField("detail", f.detail);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
