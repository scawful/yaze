#include "cli/handlers/game/overworld_tile_catalog_commands.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/util/hex_util.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"
#include "zelda3/overworld/tile_connection_graph.h"

namespace yaze::cli::handlers {
namespace {

int MapCountForRom(const Rom* rom) {
  if (rom) {
    const auto layout = rom->InspectLyraLayout();
    if (rom::IsNativeSpecialOverworldLayout(layout)) {
      return layout.capacity;
    }
  }
  return zelda3::kNumOverworldMaps;
}

absl::StatusOr<int> ParseHexOption(const resources::ArgumentParser& parser,
                                   const std::string& name, int max_val) {
  const auto raw = parser.GetString(name);
  int val = 0;
  if (!raw.has_value() || !util::ParseHexString(*raw, &val) || val < 0 ||
      val > max_val) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s must be hex in 0x0..0x%X", name, max_val));
  }
  return val;
}

absl::StatusOr<int> ParseWorldArg(const std::string& raw) {
  if (raw == "0")
    return 0;
  if (raw == "1")
    return 1;
  if (raw == "2")
    return 2;
  return overworld::ParseWorldSpecifier(raw);
}

absl::StatusOr<std::pair<int, int>> ParseCellCoords(const std::string& raw) {
  const std::vector<std::string> parts = absl::StrSplit(raw, ',');
  if (parts.size() != 2) {
    return absl::InvalidArgumentError(
        "--at expects '<x>,<y>' decimal area coordinates (e.g. 12,18)");
  }
  int x = 0;
  int y = 0;
  if (!absl::SimpleAtoi(parts[0], &x) || !absl::SimpleAtoi(parts[1], &y)) {
    return absl::InvalidArgumentError(
        "--at expects integer '<x>,<y>' coordinates");
  }
  return std::pair<int, int>{x, y};
}

void EmitQuadArray(resources::OutputFormatter& formatter, const char* key,
                   const std::array<zelda3::ResolvedQuadChr, 4>& quads) {
  formatter.BeginArray(key);
  for (int q = 0; q < 4; ++q) {
    const auto& chr = quads[q];
    formatter.BeginObject();
    formatter.AddField("quadrant", q);
    formatter.AddField("valid", chr.valid);
    formatter.AddField("source",
                       overworld::GraphicsSourceKindName(chr.source_kind));
    formatter.AddField("slot", chr.slot);
    if (chr.sheet_id >= 0) {
      formatter.AddHexField("sheet", chr.sheet_id, 2);
    } else {
      formatter.AddField("sheet", "none");
    }
    formatter.AddField("local_chr", chr.local_chr);
    formatter.AddHexField("tile8", chr.tile8_id, 3);
    formatter.AddField("palette", chr.palette);
    formatter.AddField("flip_x", chr.flip_x);
    formatter.AddField("flip_y", chr.flip_y);
    formatter.AddHexField("tile_type", chr.tile_type, 2);
    formatter.EndObject();
  }
  formatter.EndArray();
}

}  // namespace

absl::Status OverworldTileCatalogCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const int map_cap = MapCountForRom(rom);
  std::optional<int> map_filter;
  if (parser.GetString("map").has_value()) {
    ASSIGN_OR_RETURN(map_filter, ParseHexOption(parser, "map", map_cap - 1));
  }
  std::optional<int> world_filter;
  if (auto raw = parser.GetString("world"); raw.has_value()) {
    ASSIGN_OR_RETURN(world_filter, ParseWorldArg(*raw));
  }
  if (map_filter.has_value() && world_filter.has_value()) {
    ASSIGN_OR_RETURN(const int map_world,
                     overworld::InferWorldFromMapId(*map_filter, map_cap));
    if (map_world != *world_filter) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Map 0x%02X belongs to world %d, not --world %d",
                          *map_filter, map_world, *world_filter));
    }
  }
  std::optional<int> sheet_filter;
  if (parser.GetString("sheet").has_value()) {
    ASSIGN_OR_RETURN(sheet_filter, ParseHexOption(parser, "sheet", 0xFF));
  }
  std::optional<int> tile8_filter;
  if (auto raw = parser.GetString("tile8"); raw.has_value()) {
    ASSIGN_OR_RETURN(const int parsed, overworld::ParseNumeric(*raw, 0));
    if (parsed < 0 || parsed >= 0x400) {
      return absl::InvalidArgumentError("--tile8 must be in 0..0x3FF");
    }
    tile8_filter = parsed;
  }
  std::optional<uint16_t> tile16_filter;
  if (parser.GetString("tile16").has_value()) {
    ASSIGN_OR_RETURN(const int parsed,
                     ParseHexOption(parser, "tile16", 0x0FFF));
    tile16_filter = static_cast<uint16_t>(parsed);
  }
  std::optional<uint16_t> tile32_filter;
  if (parser.GetString("tile32").has_value()) {
    ASSIGN_OR_RETURN(const int parsed,
                     ParseHexOption(parser, "tile32", 0xFFFF));
    tile32_filter = static_cast<uint16_t>(parsed);
  }

  int top = 32;
  if (parser.GetString("top").has_value()) {
    auto top_or = parser.GetInt("top");
    if (!top_or.ok() || *top_or < 0) {
      return absl::InvalidArgumentError("--top must be >= 0 (0 = all)");
    }
    top = *top_or;
  }
  const bool unused_only = parser.HasFlag("unused-only");

  zelda3::TileAbstractionCatalogOptions cat_opts;
  const auto asm_root = parser.GetString("asm-root");
  ASSIGN_OR_RETURN(cat_opts.overlay_users,
                   overworld::ResolveTile16Protection(
                       *rom, project_, parser.GetString("project"), asm_root,
                       parser.GetStrings("pins")));
  const bool overlay_streams_available = true;
  int asm_files_scanned = 0;
  if (asm_root.has_value()) {
    ASSIGN_OR_RETURN(cat_opts.asm_pinned_ids,
                     overworld::CollectAsmTile16ConstantsFromDir(
                         *asm_root, &asm_files_scanned));
  }
  if (auto presets = parser.GetString("presets"); presets.has_value()) {
    cat_opts.presets_path = *presets;
  }

  auto game_data = std::make_unique<zelda3::GameData>();
  zelda3::LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *game_data, gd_opts));

  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));

  ASSIGN_OR_RETURN(const auto catalog,
                   zelda3::BuildTileAbstractionCatalog(ow, cat_opts));
  int pinned_excluded_count = 0;
  for (const auto& [pinned_id, _] : cat_opts.overlay_users) {
    if (pinned_id < catalog.global_tile16_count) {
      ++pinned_excluded_count;
    }
  }

  const auto matches_map_world = [&](const std::vector<int>& screens,
                                     const std::map<int, int>& per_map) {
    if (map_filter.has_value()) {
      auto it = per_map.find(*map_filter);
      return it != per_map.end() && it->second > 0;
    }
    if (world_filter.has_value()) {
      return std::any_of(screens.begin(), screens.end(), [&](int s) {
        const int w = (s >= 0x80) ? 2 : (s >= 0x40 ? 1 : 0);
        return w == *world_filter;
      });
    }
    return true;
  };

  formatter.BeginObject("Overworld Tile Abstraction Catalog");
  formatter.AddField("screens_scanned", catalog.screens_scanned);
  formatter.AddField("global_tile16_count", catalog.global_tile16_count);
  formatter.AddField("page_tile16_row_count", catalog.page_tile16_row_count);
  formatter.AddField("graphics_sources_resolved",
                     catalog.graphics_sources_resolved);
  formatter.AddField("overlay_streams_available", overlay_streams_available);
  formatter.AddField("pinned_excluded_count", pinned_excluded_count);
  if (asm_root.has_value()) {
    formatter.AddField("asm_files_scanned", asm_files_scanned);
    formatter.AddField("asm_pinned_count",
                       static_cast<int>(cat_opts.asm_pinned_ids.size()));
  }

  // L3 summary is always included cleanly.
  formatter.BeginObject("tile32_pool");
  formatter.AddField("pool_capacity", catalog.tile32_pool.pool_capacity);
  formatter.AddField("unique_defined", catalog.tile32_pool.unique_defined);
  formatter.AddField("placed_unique", catalog.tile32_pool.placed_unique);
  formatter.AddField("single_use_count",
                     catalog.tile32_pool.single_use_tile32_count);
  formatter.AddField(
      "orphan_count",
      static_cast<int>(catalog.tile32_pool.orphan_tile32_ids.size()));
  formatter.AddField("free_capacity", catalog.tile32_pool.free_capacity);
  formatter.EndObject();

  // Status breakdown counts across L2.
  std::array<int, 6> status_counts{};
  for (const auto& entry : catalog.tile16_entries) {
    ++status_counts[static_cast<int>(entry.status)];
  }
  formatter.BeginObject("tile16_status_counts");
  for (int i = 0; i < 6; ++i) {
    formatter.AddField(zelda3::Tile16UsageStatusName(
                           static_cast<zelda3::Tile16UsageStatus>(i)),
                       status_counts[i]);
  }
  formatter.EndObject();

  // L0 Sheet CHRs (filtered by --sheet / --map / --unused-only).
  if (sheet_filter.has_value() ||
      (!tile8_filter.has_value() && !tile16_filter.has_value() &&
       !tile32_filter.has_value())) {
    formatter.BeginArray("loaded_sheets");
    for (const auto& s : catalog.loaded_sheets) {
      if (sheet_filter.has_value() && s.sheet_id != *sheet_filter)
        continue;
      if (map_filter.has_value() &&
          !std::binary_search(s.loaded_screens.begin(), s.loaded_screens.end(),
                              *map_filter)) {
        continue;
      }
      formatter.BeginObject();
      formatter.AddHexField("sheet", s.sheet_id, 2);
      formatter.AddField("screen_count",
                         static_cast<int>(s.loaded_screens.size()));
      formatter.AddField("used_chr_count",
                         static_cast<int>(s.used_chrs.size()));
      formatter.AddField(
          "unused_chr_count",
          static_cast<int>(s.unused_chrs_on_loaded_sheets.size()));
      formatter.BeginArray("vram_slots");
      for (int slot : s.vram_slots)
        formatter.AddArrayItem(std::to_string(slot));
      formatter.EndArray();
      if (unused_only || sheet_filter.has_value()) {
        formatter.BeginArray("unused_chrs");
        for (int chr : s.unused_chrs_on_loaded_sheets)
          formatter.AddArrayItem(absl::StrFormat("0x%02X", chr));
        formatter.EndArray();
      }
      formatter.EndObject();
    }
    formatter.EndArray();
  }

  // L1 Tile8 filter view.
  if (tile8_filter.has_value()) {
    const auto& t8 = catalog.tile8_usages[*tile8_filter];
    formatter.BeginObject("tile8");
    formatter.AddHexField("tile8_id", t8.tile8_id, 3);
    formatter.AddField("slot", t8.slot);
    formatter.AddField("local_chr", t8.local_chr);
    formatter.AddHexField("tile_type", t8.tile_type, 2);
    formatter.AddField("global_quadrant_uses", t8.global_quadrant_uses);
    formatter.AddField("page_override_quadrant_uses",
                       t8.page_override_quadrant_uses);
    formatter.AddField("map_placements", t8.map_placements);
    formatter.AddField("screen_count", t8.screen_count);
    formatter.EndObject();
  }

  // L2 Tile16 entries filtered by query.
  std::vector<const zelda3::Tile16UsageEntry*> l2_rows;
  for (const auto& e : catalog.tile16_entries) {
    if (tile16_filter.has_value() && e.tile_id != *tile16_filter)
      continue;
    if (tile8_filter.has_value()) {
      bool uses_t8 = false;
      for (int q = 0; q < 4; ++q) {
        if (zelda3::Tile16QuadrantInfo(e.definition, q).id_ == *tile8_filter) {
          uses_t8 = true;
          break;
        }
      }
      if (!uses_t8)
        continue;
    }
    if (tile32_filter.has_value() &&
        !std::binary_search(e.tile32_ids.begin(), e.tile32_ids.end(),
                            *tile32_filter)) {
      continue;
    }
    if (unused_only && e.status != zelda3::Tile16UsageStatus::kFree &&
        e.status != zelda3::Tile16UsageStatus::kTile32OrphanOnly) {
      continue;
    }
    if (map_filter.has_value() && !unused_only &&
        (!e.page_map_id.has_value() || *e.page_map_id != *map_filter) &&
        !matches_map_world(e.screens, e.map_placement_counts)) {
      continue;
    }
    if (!map_filter.has_value() && world_filter.has_value() && !unused_only &&
        e.world_counts[*world_filter] == 0) {
      continue;
    }
    l2_rows.push_back(&e);
  }
  std::stable_sort(
      l2_rows.begin(), l2_rows.end(),
      [&](const zelda3::Tile16UsageEntry* a,
          const zelda3::Tile16UsageEntry* b) {
        const int ca = map_filter.has_value()
                           ? (a->map_placement_counts.contains(*map_filter)
                                  ? a->map_placement_counts.at(*map_filter)
                                  : 0)
                           : a->map_placements;
        const int cb = map_filter.has_value()
                           ? (b->map_placement_counts.contains(*map_filter)
                                  ? b->map_placement_counts.at(*map_filter)
                                  : 0)
                           : b->map_placements;
        if (ca != cb)
          return ca > cb;
        return a->tile_id < b->tile_id;
      });
  const int l2_limit = (top == 0 || tile16_filter.has_value())
                           ? static_cast<int>(l2_rows.size())
                           : std::min(top, static_cast<int>(l2_rows.size()));
  formatter.AddField("tile16_matches", static_cast<int>(l2_rows.size()));
  formatter.BeginArray("tile16");
  for (int i = 0; i < l2_limit; ++i) {
    const auto* e = l2_rows[i];
    formatter.BeginObject();
    formatter.AddHexField("tile16", e->tile_id, 3);
    if (e->page_map_id.has_value()) {
      formatter.AddHexField("page_map", *e->page_map_id, 2);
    }
    formatter.AddField("status", zelda3::Tile16UsageStatusName(e->status));
    formatter.AddField("map_placements", e->map_placements);
    if (map_filter.has_value()) {
      const auto it = e->map_placement_counts.find(*map_filter);
      formatter.AddField("map_local_placements",
                         it != e->map_placement_counts.end() ? it->second : 0);
    }
    formatter.AddField("screen_count", e->screen_count);
    formatter.AddField("tile32_refs", static_cast<int>(e->tile32_ids.size()));
    formatter.AddField("preset_refs", static_cast<int>(e->preset_ids.size()));
    formatter.AddField("asm_pinned", e->asm_pinned);
    if (!e->overlay_users.empty()) {
      formatter.BeginArray("overlay_users");
      for (const auto& u : e->overlay_users)
        formatter.AddArrayItem(u);
      formatter.EndArray();
    }
    formatter.EndObject();
  }
  formatter.EndArray();

  // L3 filtered view when --tile32 is supplied.
  if (tile32_filter.has_value() &&
      *tile32_filter < catalog.tile32_entries.size()) {
    const auto& t32 = catalog.tile32_entries[*tile32_filter];
    formatter.BeginObject("tile32");
    formatter.AddHexField("tile32_id", t32.tile32_id, 4);
    formatter.AddField("placement_count", t32.placement_count);
    formatter.AddField("screen_count", t32.screen_count);
    formatter.BeginArray("quadrant_tile16s");
    formatter.AddArrayItem(absl::StrFormat("0x%03X", t32.definition.tile0_));
    formatter.AddArrayItem(absl::StrFormat("0x%03X", t32.definition.tile1_));
    formatter.AddArrayItem(absl::StrFormat("0x%03X", t32.definition.tile2_));
    formatter.AddArrayItem(absl::StrFormat("0x%03X", t32.definition.tile3_));
    formatter.EndArray();
    formatter.EndObject();
  }

  // L4 formations when presets provided.
  if (!catalog.formations.empty()) {
    formatter.BeginArray("formations");
    for (const auto& f : catalog.formations) {
      formatter.BeginObject();
      formatter.AddField("id", f.id);
      formatter.AddField("name", f.name);
      formatter.AddField("size", absl::StrFormat("%dx%d", f.width, f.height));
      formatter.AddField("compatible_map_count",
                         static_cast<int>(f.compatible_maps.size()));
      formatter.AddField("placement_count", f.placement_count);
      formatter.AddField("screen_count", static_cast<int>(f.screens.size()));
      formatter.EndObject();
    }
    formatter.EndArray();
  }

  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldTileConnectCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const int map_cap = MapCountForRom(rom);
  ASSIGN_OR_RETURN(const int map_id,
                   ParseHexOption(parser, "map", map_cap - 1));

  const auto raw_tile = parser.GetString("tile");
  const auto raw_dir = parser.GetString("dir");
  const auto raw_at = parser.GetString("at");
  const bool has_dir_query = raw_tile.has_value() || raw_dir.has_value();
  if (has_dir_query == raw_at.has_value()) {
    return absl::InvalidArgumentError(
        "Specify either (--tile <hex> --dir <n|e|s|w>) OR --at <x,y>");
  }
  if (has_dir_query && (!raw_tile.has_value() || !raw_dir.has_value())) {
    return absl::InvalidArgumentError(
        "Directional mode requires both --tile <hex> and --dir <n|e|s|w>");
  }

  int top_k = 16;
  if (parser.GetString("top").has_value()) {
    auto top_or = parser.GetInt("top");
    if (!top_or.ok() || *top_or <= 0) {
      return absl::InvalidArgumentError("--top must be a positive integer");
    }
    top_k = *top_or;
  }

  auto game_data = std::make_unique<zelda3::GameData>();
  zelda3::LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *game_data, gd_opts));

  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));

  zelda3::TileConnectionQueryResult query_result;
  if (has_dir_query) {
    ASSIGN_OR_RETURN(const int tile_id, ParseHexOption(parser, "tile", 0x0FFF));
    ASSIGN_OR_RETURN(const auto dir, zelda3::ParseCardinalDir(*raw_dir));
    ASSIGN_OR_RETURN(
        query_result,
        zelda3::RankDirectionalConnections(
            ow, map_id, static_cast<uint16_t>(tile_id), dir, top_k));
  } else {
    ASSIGN_OR_RETURN(const auto coords, ParseCellCoords(*raw_at));
    ASSIGN_OR_RETURN(query_result,
                     zelda3::SolveCellConnections(ow, map_id, coords.first,
                                                  coords.second, top_k));
  }

  formatter.BeginObject("Overworld Tile8 Connections");
  formatter.AddHexField("map_id", query_result.map_id, 2);
  formatter.AddHexField("source_map_id", query_result.source_map_id, 2);
  if (query_result.anchor_tile_id.has_value()) {
    formatter.AddHexField("anchor_tile", *query_result.anchor_tile_id, 3);
    formatter.AddField("direction", zelda3::CardinalDirName(*query_result.dir));
    EmitQuadArray(formatter, "anchor_quadrants", query_result.anchor_quadrants);
  }
  if (query_result.current_cell_tile_id.has_value()) {
    formatter.AddHexField("current_cell_tile",
                          *query_result.current_cell_tile_id, 3);
  }
  formatter.AddField("candidates_evaluated", query_result.candidates_evaluated);
  formatter.AddField("rejected_broken_slots",
                     query_result.rejected_broken_slots);
  formatter.AddField("candidate_count",
                     static_cast<int>(query_result.candidates.size()));

  formatter.BeginArray("candidates");
  for (const auto& c : query_result.candidates) {
    formatter.BeginObject();
    formatter.AddHexField("tile16", c.tile_id, 3);
    formatter.AddField("page_override", c.is_page_override);
    formatter.AddField("score", absl::StrFormat("%.2f", c.score));
    formatter.AddField("empirical_seam_count", c.empirical_seam_count);
    formatter.AddField("same_area_seam_count", c.same_area_seam_count);
    formatter.AddField("same_map_seam_count", c.same_map_seam_count);
    formatter.AddField("seam_pixel_matches", c.seam_pixel_matches);
    formatter.BeginArray("bonds");
    for (const auto& bond : zelda3::TileBondFlagNames(c.bond_flags)) {
      formatter.AddArrayItem(bond);
    }
    formatter.EndArray();
    EmitQuadArray(formatter, "quadrants", c.quadrants);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
