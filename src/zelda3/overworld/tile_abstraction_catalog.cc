#include "zelda3/overworld/tile_abstraction_catalog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {

namespace {

constexpr int kTile8Count = 0x400;
constexpr int kMaxTile16Entries = kNumTile16Individual;  // 4096
constexpr int kScreenGridDim = 32;
constexpr int kMap32GridDim = 16;
constexpr int kMaxSampleFormationPlacements = 256;

int FlipBucket(const gfx::TileInfo& info) {
  return (info.horizontal_mirror_ ? 1 : 0) | (info.vertical_mirror_ ? 2 : 0);
}

uint64_t PackTile32Key(uint16_t t0, uint16_t t1, uint16_t t2, uint16_t t3) {
  return static_cast<uint64_t>(t0) | (static_cast<uint64_t>(t1) << 16) |
         (static_cast<uint64_t>(t2) << 32) | (static_cast<uint64_t>(t3) << 48);
}

uint32_t PageOverrideKey(int map_id, uint16_t tile_id) {
  return (static_cast<uint32_t>(map_id) << 16) | tile_id;
}

int WorldIndexForMap(int map_id) {
  if (map_id >= kSpecialWorldMapIdStart)
    return 2;
  if (map_id >= kDarkWorldMapIdStart)
    return 1;
  return 0;
}

int ResolveTile32PoolCapacity(const Overworld& overworld) {
  if (overworld.descriptor_layout().presence ==
          rom::LyraLayoutPresence::kValid &&
      overworld.descriptor_layout().revision >= 3) {
    return kMap32DefinitionCapacityExpanded;
  }
  if (overworld.expanded_tile32()) {
    return kMap32DefinitionCapacityExpanded;
  }
  if (overworld.rom() != nullptr && overworld.rom()->is_loaded()) {
    return Map32DefinitionCapacityForProfile(
        DetectOverworldRomProfile(*overworld.rom()));
  }
  return kMap32DefinitionCapacityVanilla;
}

struct ParsedFormation {
  std::string id;
  std::string name;
  int width = 0;
  int height = 0;
  std::vector<int> tiles;
  std::set<uint16_t> required_tiles;
};

absl::StatusOr<std::vector<ParsedFormation>> ParseFormationPresets(
    const TileAbstractionCatalogOptions& options) {
  std::string json_text = options.presets_json;
  if (json_text.empty() && !options.presets_path.empty()) {
    std::ifstream file(options.presets_path, std::ios::binary);
    if (!file) {
      return absl::NotFoundError(
          absl::StrFormat("Cannot read preset JSON: %s", options.presets_path));
    }
    json_text.assign(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
  }
  if (json_text.empty()) {
    return std::vector<ParsedFormation>{};
  }

  nlohmann::json root = nlohmann::json::parse(json_text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError(
        "Formation presets JSON must be an object");
  }
  if (root.contains("version") && (!root["version"].is_number_integer() ||
                                   root["version"].get<int>() != 1)) {
    return absl::InvalidArgumentError(
        "Unsupported formation presets JSON version (expected 1)");
  }
  if (!root.contains("presets") || !root["presets"].is_array()) {
    return absl::InvalidArgumentError(
        "Formation presets JSON missing 'presets' array");
  }

  std::vector<ParsedFormation> result;
  for (size_t i = 0; i < root["presets"].size(); ++i) {
    const auto& obj = root["presets"][i];
    if (!obj.is_object()) {
      return absl::InvalidArgumentError(
          "Formation preset entry must be object");
    }
    ParsedFormation p;
    p.id = obj.value("id", absl::StrFormat("preset_%zu", i));
    p.name = obj.value("name", p.id);
    p.width = obj.value("width", 0);
    p.height = obj.value("height", 0);
    if (p.width <= 0 || p.height <= 0 || p.width > kScreenGridDim ||
        p.height > kScreenGridDim) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Formation preset '%s' has invalid dimensions %dx%d",
                          p.id, p.width, p.height));
    }
    if (!obj.contains("tiles") || !obj["tiles"].is_array()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Formation preset '%s' missing 'tiles' array", p.id));
    }
    const auto& raw_tiles = obj["tiles"];
    const size_t expected = static_cast<size_t>(p.width) * p.height;
    p.tiles.reserve(expected);
    auto append_tile_cell = [&](const nlohmann::json& cell) -> absl::Status {
      if (!cell.is_number_integer()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Formation preset '%s' contains non-integer tile id", p.id));
      }
      const int val = cell.get<int>();
      if (val < -1 || val >= kMaxTile16Entries) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Formation preset '%s' tile id %d out of range", p.id, val));
      }
      p.tiles.push_back(val);
      if (val >= 0) {
        p.required_tiles.insert(static_cast<uint16_t>(val));
      }
      return absl::OkStatus();
    };

    if (!raw_tiles.empty() && raw_tiles[0].is_array()) {
      if (raw_tiles.size() != static_cast<size_t>(p.height)) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Formation preset '%s' rows %zu != height %d", p.id,
                            raw_tiles.size(), p.height));
      }
      for (const auto& row : raw_tiles) {
        if (!row.is_array() || row.size() != static_cast<size_t>(p.width)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Formation preset '%s' row width mismatch (expected %d)", p.id,
              p.width));
        }
        for (const auto& cell : row) {
          RETURN_IF_ERROR(append_tile_cell(cell));
        }
      }
    } else {
      if (raw_tiles.size() != expected) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Formation preset '%s' tiles length %zu != %zu",
                            p.id, raw_tiles.size(), expected));
      }
      for (const auto& cell : raw_tiles) {
        RETURN_IF_ERROR(append_tile_cell(cell));
      }
    }
    result.push_back(std::move(p));
  }
  return result;
}

using ScreenChrSources =
    std::array<OverworldMap::GraphicsCharacterSource, kTile8Count>;

bool Tile16ValidOnScreen(const gfx::Tile16& def,
                         const ScreenChrSources& sources) {
  for (int q = 0; q < 4; ++q) {
    const int t8 = Tile16QuadrantInfo(def, q).id_;
    if (t8 < 0 || t8 >= kTile8Count ||
        sources[t8].kind ==
            OverworldMap::GraphicsCharacterSource::Kind::kNone) {
      return false;
    }
  }
  return true;
}

int SheetChrMapKey(int sheet_id, int local_chr) {
  return (sheet_id << 6) | (local_chr & 0x3F);
}

}  // namespace

const char* Tile16UsageStatusName(Tile16UsageStatus status) {
  switch (status) {
    case Tile16UsageStatus::kPlaced:
      return "placed";
    case Tile16UsageStatus::kPageOverrideUsed:
      return "page_override_used";
    case Tile16UsageStatus::kOverlayOrAsmPinned:
      return "overlay_or_asm_pinned";
    case Tile16UsageStatus::kPresetOnly:
      return "preset_only";
    case Tile16UsageStatus::kTile32OrphanOnly:
      return "tile32_orphan_only";
    case Tile16UsageStatus::kFree:
      return "free";
  }
  return "free";
}

absl::StatusOr<TileAbstractionCatalog> BuildTileAbstractionCatalog(
    Overworld& overworld, const TileAbstractionCatalogOptions& options) {
  if (!overworld.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }

  ASSIGN_OR_RETURN(auto parsed_presets, ParseFormationPresets(options));

  const int map_count =
      std::min(static_cast<int>(overworld.overworld_maps().size()),
               overworld.materialized_map_count());
  if (map_count <= 0) {
    return absl::FailedPreconditionError("Overworld has no materialized maps");
  }

  TileAbstractionCatalog catalog;
  catalog.screens_scanned = map_count;

  const auto& global_tiles16 = overworld.tiles16();
  const int tile16_count =
      std::min(static_cast<int>(global_tiles16.size()), kMaxTile16Entries);
  catalog.global_tile16_count = tile16_count;

  const auto& page_rows = overworld.page_tile16();
  catalog.page_tile16_row_count = static_cast<int>(page_rows.size());
  const auto& tile_types = overworld.all_tiles_types();

  // Initialize L1 (0..1023).
  catalog.tile8_usages.resize(kTile8Count);
  for (int t8 = 0; t8 < kTile8Count; ++t8) {
    auto& entry = catalog.tile8_usages[t8];
    entry.tile8_id = t8;
    entry.slot = t8 / 64;
    entry.local_chr = t8 % 64;
    entry.tile_type = tile_types[t8];
  }
  std::vector<std::set<int>> tile8_screens(kTile8Count);

  // Initialize L2 global entries (0..tile16_count-1) + page rows.
  catalog.tile16_entries.resize(static_cast<size_t>(tile16_count) +
                                page_rows.size());
  std::unordered_map<uint32_t, size_t> page_entry_lookup;
  std::vector<bool> map_has_overrides(map_count, false);
  std::vector<std::vector<size_t>> page_entries_by_map(map_count);

  for (int id = 0; id < tile16_count; ++id) {
    auto& entry = catalog.tile16_entries[id];
    entry.tile_id = static_cast<uint16_t>(id);
    entry.definition = global_tiles16[id];
    if (auto it = options.overlay_users.find(static_cast<uint16_t>(id));
        it != options.overlay_users.end()) {
      entry.overlay_users.assign(it->second.begin(), it->second.end());
    }
    entry.asm_pinned =
        options.asm_pinned_ids.contains(static_cast<uint16_t>(id));

    for (int q = 0; q < 4; ++q) {
      const auto& info = Tile16QuadrantInfo(entry.definition, q);
      if (info.id_ < kTile8Count) {
        auto& t8 = catalog.tile8_usages[info.id_];
        ++t8.global_quadrant_uses;
        ++t8.flip_counts[FlipBucket(info)];
        if (info.palette_ < 8) {
          ++t8.palette_counts[info.palette_];
        }
        ++catalog.tile_type_definition_counts[t8.tile_type];
      }
    }
  }

  for (size_t i = 0; i < page_rows.size(); ++i) {
    const auto& row = page_rows[i];
    const size_t idx = static_cast<size_t>(tile16_count) + i;
    auto& entry = catalog.tile16_entries[idx];
    entry.tile_id = row.tile_id;
    entry.page_map_id = static_cast<int>(row.map_id);
    entry.definition = gfx::Tile16(
        gfx::WordToTileInfo(row.words[0]), gfx::WordToTileInfo(row.words[1]),
        gfx::WordToTileInfo(row.words[2]), gfx::WordToTileInfo(row.words[3]));
    if (auto it = options.overlay_users.find(row.tile_id);
        it != options.overlay_users.end()) {
      entry.overlay_users.assign(it->second.begin(), it->second.end());
    }
    entry.asm_pinned = options.asm_pinned_ids.contains(row.tile_id);

    if (row.tile_id < tile16_count) {
      catalog.tile16_entries[row.tile_id].override_map_ids.push_back(
          static_cast<int>(row.map_id));
    }
    if (row.map_id < map_count) {
      map_has_overrides[row.map_id] = true;
      page_entries_by_map[row.map_id].push_back(idx);
      page_entry_lookup[PageOverrideKey(row.map_id, row.tile_id)] = idx;
    }

    for (int q = 0; q < 4; ++q) {
      const auto& info = Tile16QuadrantInfo(entry.definition, q);
      if (info.id_ < kTile8Count) {
        auto& t8 = catalog.tile8_usages[info.id_];
        ++t8.page_override_quadrant_uses;
        ++t8.flip_counts[FlipBucket(info)];
        if (info.palette_ < 8) {
          ++t8.palette_counts[info.palette_];
        }
        ++catalog.tile_type_definition_counts[t8.tile_type];
      }
    }
  }

  // Preset cross-references on L2 global definitions.
  for (const auto& preset : parsed_presets) {
    for (uint16_t tid : preset.required_tiles) {
      if (tid < tile16_count) {
        catalog.tile16_entries[tid].preset_ids.push_back(preset.id);
      }
    }
  }

  // Initialize L3 Tile32 index.
  const auto tiles32_unique = overworld.tiles32_unique();
  catalog.tile32_pool.unique_defined = static_cast<int>(tiles32_unique.size());
  catalog.tile32_pool.pool_capacity = ResolveTile32PoolCapacity(overworld);
  catalog.tile32_entries.resize(tiles32_unique.size());
  std::unordered_map<uint64_t, uint16_t> tile32_lookup;
  tile32_lookup.reserve(tiles32_unique.size() * 2 + 1);
  for (size_t i = 0; i < tiles32_unique.size(); ++i) {
    auto& entry = catalog.tile32_entries[i];
    entry.tile32_id = static_cast<uint16_t>(i);
    entry.definition = tiles32_unique[i];
    const uint64_t key =
        PackTile32Key(entry.definition.tile0_, entry.definition.tile1_,
                      entry.definition.tile2_, entry.definition.tile3_);
    tile32_lookup.try_emplace(key, static_cast<uint16_t>(i));

    for (uint16_t qtile : {entry.definition.tile0_, entry.definition.tile1_,
                           entry.definition.tile2_, entry.definition.tile3_}) {
      if (qtile < tile16_count) {
        catalog.tile16_entries[qtile].tile32_ids.push_back(
            static_cast<uint16_t>(i));
      }
    }
  }
  for (int id = 0; id < tile16_count; ++id) {
    auto& ids = catalog.tile16_entries[id].tile32_ids;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  }

  // L0 tracking structures keyed by (sheet_id, local_chr).
  std::map<int, SheetChrUsage> sheet_chr_map;
  std::map<int, std::set<uint16_t>> sheet_chr_global_t16;
  std::map<int, std::set<std::pair<uint16_t, uint16_t>>> sheet_chr_page_t16;
  std::map<int, std::set<int>> loaded_sheet_slots;
  std::map<int, std::vector<int>> loaded_sheet_screens;
  std::unordered_map<int, ScreenChrSources> resolved_source_cache;

  auto get_screen_sources = [&](int map_id) -> const ScreenChrSources* {
    if (!options.resolve_graphics_sources) {
      return nullptr;
    }
    const auto* map = overworld.overworld_map(map_id);
    if (!map) {
      return nullptr;
    }
    const int source_map =
        map->uses_native_screen_appearance() ? map_id : map->parent();
    if (auto cached = resolved_source_cache.find(source_map);
        cached != resolved_source_cache.end()) {
      return &cached->second;
    }
    if (overworld.rom() != nullptr) {
      (void)overworld.EnsureMapBuilt(source_map);
    }
    const auto* resolved = overworld.overworld_map(source_map);
    if (!resolved) {
      return nullptr;
    }
    ScreenChrSources sources;
    bool any_resolved = false;
    for (int t8 = 0; t8 < kTile8Count; ++t8) {
      sources[t8] = resolved->GraphicsSourceForCharacter(t8);
      if (sources[t8].kind !=
          OverworldMap::GraphicsCharacterSource::Kind::kNone) {
        any_resolved = true;
      }
    }
    if (!any_resolved) {
      return nullptr;
    }
    catalog.graphics_sources_resolved = true;
    auto [it, inserted] = resolved_source_cache.emplace(source_map, sources);
    return &it->second;
  };

  // Precompute global Tile16 references per (slot, local_chr) so resolving a
  // sheet on any screen binds L0 global_tile16_defs without O(192*4096) work.
  std::array<std::vector<uint16_t>, kTile8Count> global_t16_by_t8;
  for (int id = 0; id < tile16_count; ++id) {
    const auto& def = global_tiles16[id];
    std::array<int, 4> used_t8 = {def.tile0_.id_, def.tile1_.id_,
                                  def.tile2_.id_, def.tile3_.id_};
    std::sort(used_t8.begin(), used_t8.end());
    for (int q = 0; q < 4; ++q) {
      if (q > 0 && used_t8[q] == used_t8[q - 1])
        continue;
      if (used_t8[q] >= 0 && used_t8[q] < kTile8Count) {
        global_t16_by_t8[used_t8[q]].push_back(static_cast<uint16_t>(id));
      }
    }
  }

  std::unordered_set<uint64_t> placed_quad_set;
  std::vector<FormationCatalogEntry> formation_results;
  formation_results.reserve(parsed_presets.size());
  for (const auto& p : parsed_presets) {
    FormationCatalogEntry out;
    out.id = p.id;
    out.name = p.name;
    out.width = p.width;
    out.height = p.height;
    out.tiles = p.tiles;
    formation_results.push_back(std::move(out));
  }

  std::array<uint16_t, kScreenGridDim * kScreenGridDim> screen_grid{};

  for (int map_id = 0; map_id < map_count; ++map_id) {
    const int world = WorldIndexForMap(map_id);
    const auto& grid = overworld.GetMapTiles(world);
    const int local = map_id % kNumMapsPerWorld;
    const int x0 = (local % 8) * kScreenGridDim;
    const int y0 = (local / 8) * kScreenGridDim;
    if (x0 + kScreenGridDim > static_cast<int>(grid.size())) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Overworld tile grid missing map 0x%02X", map_id));
    }
    for (int x = 0; x < kScreenGridDim; ++x) {
      if (y0 + kScreenGridDim > static_cast<int>(grid[x0 + x].size())) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Overworld tile grid column short for 0x%02X", map_id));
      }
      for (int y = 0; y < kScreenGridDim; ++y) {
        screen_grid[y * kScreenGridDim + x] = grid[x0 + x][y0 + y];
      }
    }

    const ScreenChrSources* sources = get_screen_sources(map_id);
    std::set<int> sheets_seen_on_screen;
    if (sources != nullptr) {
      // Seed L0 for every loaded sheet on this screen, tracking VRAM slots and
      // global/page definitions referencing each (sheet_id, local_chr).
      for (int t8 = 0; t8 < kTile8Count; ++t8) {
        const auto& src = (*sources)[t8];
        if (src.sheet < 0)
          continue;
        const int key = SheetChrMapKey(src.sheet, t8 % 64);
        auto& chr = sheet_chr_map[key];
        chr.sheet_id = src.sheet;
        chr.local_chr = t8 % 64;
        chr.vram_slots.insert(src.slot);
        chr.high_palette_half |= src.high_palette_half;
        if (src.kind ==
            OverworldMap::GraphicsCharacterSource::Kind::kAnimatedSheet) {
          chr.animated_slot7_top = true;
        }
        sheets_seen_on_screen.insert(src.sheet);
        loaded_sheet_slots[src.sheet].insert(src.slot);

        auto& gset = sheet_chr_global_t16[key];
        for (uint16_t tid : global_t16_by_t8[t8]) {
          gset.insert(tid);
        }
      }
      for (int s : sheets_seen_on_screen) {
        loaded_sheet_screens[s].push_back(map_id);
      }
      for (size_t idx : page_entries_by_map[map_id]) {
        const auto& pentry = catalog.tile16_entries[idx];
        for (int q = 0; q < 4; ++q) {
          const int t8 = Tile16QuadrantInfo(pentry.definition, q).id_;
          if (t8 >= 0 && t8 < kTile8Count && (*sources)[t8].sheet >= 0) {
            const int key = SheetChrMapKey((*sources)[t8].sheet, t8 % 64);
            sheet_chr_page_t16[key].insert(
                {static_cast<uint16_t>(map_id), pentry.tile_id});
          }
        }
      }
    }

    // Per-screen tile16 placement counting -> L2, L1, L0.
    std::map<size_t, int> screen_entry_counts;
    for (int cell = 0; cell < kScreenGridDim * kScreenGridDim; ++cell) {
      const uint16_t tid = screen_grid[cell];
      size_t entry_idx =
          tid < tile16_count ? static_cast<size_t>(tid) : SIZE_MAX;
      if (map_has_overrides[map_id]) {
        if (auto it = page_entry_lookup.find(PageOverrideKey(map_id, tid));
            it != page_entry_lookup.end()) {
          entry_idx = it->second;
        }
      }
      if (entry_idx == SIZE_MAX) {
        continue;
      }
      ++screen_entry_counts[entry_idx];
    }

    for (const auto& [entry_idx, count] : screen_entry_counts) {
      auto& entry = catalog.tile16_entries[entry_idx];
      entry.map_placements += count;
      ++entry.screen_count;
      entry.world_counts[world] += count;
      entry.screens.push_back(map_id);
      entry.map_placement_counts[map_id] = count;

      for (int q = 0; q < 4; ++q) {
        const int t8 = Tile16QuadrantInfo(entry.definition, q).id_;
        if (t8 >= 0 && t8 < kTile8Count) {
          auto& t8_entry = catalog.tile8_usages[t8];
          t8_entry.map_placements += count;
          tile8_screens[t8].insert(map_id);
          catalog.tile_type_placement_counts[t8_entry.tile_type] += count;

          if (sources != nullptr && (*sources)[t8].sheet >= 0) {
            const int key = SheetChrMapKey((*sources)[t8].sheet, t8 % 64);
            auto& chr = sheet_chr_map[key];
            chr.map_placements += count;
            chr.map_placement_counts[map_id] += count;
          }
        }
      }
    }

    // L3: Scan 16x16 Map32 grid for this screen.
    std::map<uint16_t, int> screen_tile32_counts;
    for (int my = 0; my < kMap32GridDim; ++my) {
      for (int mx = 0; mx < kMap32GridDim; ++mx) {
        const int tx = mx * 2;
        const int ty = my * 2;
        const uint16_t tl = screen_grid[ty * kScreenGridDim + tx];
        const uint16_t tr = screen_grid[ty * kScreenGridDim + tx + 1];
        const uint16_t bl = screen_grid[(ty + 1) * kScreenGridDim + tx];
        const uint16_t br = screen_grid[(ty + 1) * kScreenGridDim + tx + 1];
        const uint64_t key = PackTile32Key(tl, tr, bl, br);
        placed_quad_set.insert(key);
        if (auto it = tile32_lookup.find(key); it != tile32_lookup.end()) {
          ++screen_tile32_counts[it->second];
        }
      }
    }
    for (const auto& [t32_id, count] : screen_tile32_counts) {
      auto& t32 = catalog.tile32_entries[t32_id];
      t32.placement_count += count;
      ++t32.screen_count;
      t32.screens.push_back(map_id);
      t32.map_placement_counts[map_id] = count;
    }

    // L4: Scan formation presets (sheet compatibility + exact grid placements).
    for (size_t pi = 0; pi < parsed_presets.size(); ++pi) {
      const auto& p = parsed_presets[pi];
      auto& fout = formation_results[pi];
      if (sources != nullptr) {
        bool compatible = true;
        for (uint16_t tid : p.required_tiles) {
          size_t eidx =
              tid < tile16_count ? static_cast<size_t>(tid) : SIZE_MAX;
          if (map_has_overrides[map_id]) {
            if (auto it = page_entry_lookup.find(PageOverrideKey(map_id, tid));
                it != page_entry_lookup.end()) {
              eidx = it->second;
            }
          }
          if (eidx == SIZE_MAX ||
              !Tile16ValidOnScreen(catalog.tile16_entries[eidx].definition,
                                   *sources)) {
            compatible = false;
            break;
          }
        }
        if (compatible) {
          fout.compatible_maps.push_back(map_id);
        }
      }

      int screen_matches = 0;
      const int max_y = kScreenGridDim - p.height;
      const int max_x = kScreenGridDim - p.width;
      for (int y = 0; y <= max_y; ++y) {
        for (int x = 0; x <= max_x; ++x) {
          bool matched = true;
          for (int dy = 0; dy < p.height && matched; ++dy) {
            for (int dx = 0; dx < p.width; ++dx) {
              const int expected = p.tiles[dy * p.width + dx];
              if (expected < 0)
                continue;
              if (screen_grid[(y + dy) * kScreenGridDim + (x + dx)] !=
                  static_cast<uint16_t>(expected)) {
                matched = false;
                break;
              }
            }
          }
          if (matched) {
            ++fout.placement_count;
            ++screen_matches;
            if (static_cast<int>(fout.placements.size()) <
                kMaxSampleFormationPlacements) {
              fout.placements.push_back({map_id, x, y});
            }
          }
        }
      }
      if (screen_matches > 0) {
        fout.screens.push_back(map_id);
      }
    }
  }

  // Refine L4 compatibility: when a preset has >= 1 observed placement on a
  // reference screen with resolved sheet sources, restrict `compatible_maps`
  // to screens whose VRAM slots resolve to the exact same source sheet IDs for
  // each required quadrant Tile8 (skipping pure empty/generic fallback).
  if (options.resolve_graphics_sources) {
    for (size_t pi = 0; pi < parsed_presets.size(); ++pi) {
      auto& fout = formation_results[pi];
      if (fout.screens.empty() || fout.compatible_maps.empty()) {
        continue;
      }
      const int ref_map = fout.screens[0];
      const ScreenChrSources* ref_sources = get_screen_sources(ref_map);
      if (ref_sources == nullptr) {
        continue;
      }
      std::vector<std::pair<int, int>> required_t8_sheets;
      for (uint16_t tid : parsed_presets[pi].required_tiles) {
        size_t eidx = tid < tile16_count ? static_cast<size_t>(tid) : SIZE_MAX;
        if (map_has_overrides[ref_map]) {
          if (auto it = page_entry_lookup.find(PageOverrideKey(ref_map, tid));
              it != page_entry_lookup.end()) {
            eidx = it->second;
          }
        }
        if (eidx == SIZE_MAX) {
          continue;
        }
        const auto& def = catalog.tile16_entries[eidx].definition;
        for (int q = 0; q < 4; ++q) {
          const int t8 = Tile16QuadrantInfo(def, q).id_;
          if (t8 >= 0 && t8 < kTile8Count && (*ref_sources)[t8].sheet >= 0) {
            required_t8_sheets.emplace_back(t8, (*ref_sources)[t8].sheet);
          }
        }
      }
      if (required_t8_sheets.empty()) {
        continue;
      }
      std::vector<int> filtered;
      filtered.reserve(fout.compatible_maps.size());
      for (int cand_map : fout.compatible_maps) {
        const ScreenChrSources* cand_sources = get_screen_sources(cand_map);
        if (cand_sources == nullptr) {
          continue;
        }
        bool sheets_match = true;
        for (const auto& [t8, expected_sheet] : required_t8_sheets) {
          if ((*cand_sources)[t8].sheet != expected_sheet) {
            sheets_match = false;
            break;
          }
        }
        if (sheets_match) {
          filtered.push_back(cand_map);
        }
      }
      fout.compatible_maps = std::move(filtered);
    }
  }

  // Finalize L1 screen counts.
  for (int t8 = 0; t8 < kTile8Count; ++t8) {
    catalog.tile8_usages[t8].screen_count =
        static_cast<int>(tile8_screens[t8].size());
  }

  // Finalize L0 vectors + unused CHRs on loaded sheets.
  catalog.sheet_chrs.reserve(sheet_chr_map.size());
  for (auto& [key, chr] : sheet_chr_map) {
    if (auto it = sheet_chr_global_t16.find(key);
        it != sheet_chr_global_t16.end()) {
      chr.global_tile16_ids.assign(it->second.begin(), it->second.end());
    }
    if (auto it = sheet_chr_page_t16.find(key);
        it != sheet_chr_page_t16.end()) {
      chr.page_tile16_ids.assign(it->second.begin(), it->second.end());
    }
    for (const auto& [mid, cnt] : chr.map_placement_counts) {
      if (cnt > 0) {
        chr.screens.push_back(mid);
      }
    }
    catalog.sheet_chrs.push_back(std::move(chr));
  }
  for (const auto& [sheet_id, screens] : loaded_sheet_screens) {
    LoadedSheetSummary summary;
    summary.sheet_id = sheet_id;
    summary.vram_slots = loaded_sheet_slots[sheet_id];
    summary.loaded_screens = screens;
    for (int local_chr = 0; local_chr < 64; ++local_chr) {
      const auto it = sheet_chr_map.find(SheetChrMapKey(sheet_id, local_chr));
      if (it != sheet_chr_map.end() && it->second.map_placements > 0) {
        summary.used_chrs.push_back(local_chr);
      } else {
        summary.unused_chrs_on_loaded_sheets.push_back(local_chr);
      }
    }
    catalog.loaded_sheets.push_back(std::move(summary));
  }

  // Finalize L2 statuses: check if a global ID has any placed page override.
  std::vector<bool> global_has_placed_override(tile16_count, false);
  for (size_t i = 0; i < page_rows.size(); ++i) {
    auto& entry = catalog.tile16_entries[static_cast<size_t>(tile16_count) + i];
    if (entry.map_placements > 0) {
      entry.status = Tile16UsageStatus::kPageOverrideUsed;
      if (entry.tile_id < tile16_count) {
        global_has_placed_override[entry.tile_id] = true;
      }
    } else if (!entry.overlay_users.empty() || entry.asm_pinned) {
      entry.status = Tile16UsageStatus::kOverlayOrAsmPinned;
    } else if (!entry.preset_ids.empty()) {
      entry.status = Tile16UsageStatus::kPresetOnly;
    } else {
      entry.status = Tile16UsageStatus::kFree;
    }
  }
  for (int id = 0; id < tile16_count; ++id) {
    auto& entry = catalog.tile16_entries[id];
    if (entry.map_placements > 0) {
      entry.status = Tile16UsageStatus::kPlaced;
    } else if (global_has_placed_override[id]) {
      entry.status = Tile16UsageStatus::kPageOverrideUsed;
    } else if (!entry.overlay_users.empty() || entry.asm_pinned) {
      entry.status = Tile16UsageStatus::kOverlayOrAsmPinned;
    } else if (!entry.preset_ids.empty()) {
      entry.status = Tile16UsageStatus::kPresetOnly;
    } else if (!entry.tile32_ids.empty()) {
      entry.status = Tile16UsageStatus::kTile32OrphanOnly;
    } else {
      entry.status = Tile16UsageStatus::kFree;
    }
  }

  // Finalize L3 pool summary.
  catalog.tile32_pool.placed_unique = static_cast<int>(placed_quad_set.size());
  catalog.tile32_pool.free_capacity = std::max(
      0, catalog.tile32_pool.pool_capacity - catalog.tile32_pool.placed_unique);
  for (const auto& t32 : catalog.tile32_entries) {
    if (t32.placement_count == 0) {
      catalog.tile32_pool.orphan_tile32_ids.push_back(t32.tile32_id);
    } else if (t32.placement_count == 1) {
      ++catalog.tile32_pool.single_use_tile32_count;
    }
  }

  catalog.formations = std::move(formation_results);
  return catalog;
}

std::vector<SheetTile16Use> Tile16sForSheet(
    const TileAbstractionCatalog& catalog, int sheet_id) {
  std::map<uint16_t, SheetTile16Use> global;
  std::map<std::pair<uint16_t, uint16_t>, SheetTile16Use> pages;
  for (const auto& chr : catalog.sheet_chrs) {
    if (chr.sheet_id != sheet_id) {
      continue;
    }
    for (uint16_t id : chr.global_tile16_ids) {
      auto& use = global[id];
      use.tile16_id = id;
      use.page_local = false;
      for (int map_id : chr.screens) {
        if (std::find(use.maps.begin(), use.maps.end(), map_id) ==
            use.maps.end()) {
          use.maps.push_back(map_id);
        }
      }
    }
    for (const auto& [map_id, tile_id] : chr.page_tile16_ids) {
      auto& use = pages[{static_cast<uint16_t>(map_id), tile_id}];
      use.tile16_id = tile_id;
      use.page_local = true;
      if (std::find(use.maps.begin(), use.maps.end(), map_id) ==
          use.maps.end()) {
        use.maps.push_back(map_id);
      }
    }
  }
  std::vector<SheetTile16Use> out;
  out.reserve(global.size() + pages.size());
  for (auto& [id, use] : global) {
    (void)id;
    std::sort(use.maps.begin(), use.maps.end());
    out.push_back(std::move(use));
  }
  for (auto& [key, use] : pages) {
    (void)key;
    std::sort(use.maps.begin(), use.maps.end());
    out.push_back(std::move(use));
  }
  return out;
}

}  // namespace yaze::zelda3
