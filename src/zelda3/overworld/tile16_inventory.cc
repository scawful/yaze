#include "zelda3/overworld/tile16_inventory.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "nlohmann/json.hpp"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {
namespace {

constexpr uint8_t kTileTypePortal64 = 0x64;
constexpr uint8_t kTileTypeMinish65 = 0x65;

bool ParseHexOrIntU16(const nlohmann::json& val, uint16_t* out) {
  if (val.is_number_unsigned()) {
    const uint64_t n = val.get<uint64_t>();
    if (n > 0xFFFFu) {
      return false;
    }
    *out = static_cast<uint16_t>(n);
    return true;
  }
  if (val.is_number_integer()) {
    const int64_t n = val.get<int64_t>();
    if (n < 0 || n > 0xFFFF) {
      return false;
    }
    *out = static_cast<uint16_t>(n);
    return true;
  }
  if (val.is_string()) {
    const std::string raw = val.get<std::string>();
    std::string s(absl::StripAsciiWhitespace(raw));
    if (s.empty()) {
      return false;
    }
    if (s[0] == '$') {
      s = s.substr(1);
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
      s = s.substr(2);
    }
    uint32_t parsed = 0;
    if (!util::ParseHexString(s, &parsed) || parsed > 0xFFFFu) {
      return false;
    }
    *out = static_cast<uint16_t>(parsed);
    return true;
  }
  return false;
}

bool ParseHexOrIntU8(const nlohmann::json& val, uint8_t* out) {
  uint16_t tmp = 0;
  if (!ParseHexOrIntU16(val, &tmp) || tmp > 0xFFu) {
    return false;
  }
  *out = static_cast<uint8_t>(tmp);
  return true;
}

bool IsBlankTile16(const gfx::Tile16& tile) {
  for (int q = 0; q < 4; ++q) {
    const auto& info = Tile16QuadrantInfo(tile, q);
    if (info.id_ != 0 || info.palette_ != 0 || info.horizontal_mirror_ ||
        info.vertical_mirror_ || info.over_) {
      return false;
    }
  }
  return true;
}

std::array<uint8_t, 4> ComputeTile16QuadrantTypes(
    const gfx::Tile16& tile, const std::array<uint8_t, kNumTileTypes>& types) {
  std::array<uint8_t, 4> result{};
  for (int q = 0; q < 4; ++q) {
    const uint16_t chr = Tile16QuadrantInfo(tile, q).id_;
    result[q] = chr < types.size() ? types[chr] : 0;
  }
  return result;
}

std::string InferHeuristicCategory(const gfx::Tile16& tile,
                                   const std::array<uint8_t, 4>& tt,
                                   bool portal_64, bool minish_65) {
  if (portal_64) {
    return "stumps_portal";
  }
  if (minish_65) {
    return "bridges_minish";
  }
  if (IsBlankTile16(tile)) {
    return "unused_blank";
  }
  bool has_water = false;
  bool has_ledge_or_stair = false;
  bool has_interactable = false;
  bool has_solid = false;
  for (uint8_t t : tt) {
    if (t == 0x08 || t == 0x09 || t == 0x0A) {
      has_water = true;
    } else if ((t >= 0x28 && t <= 0x2F) || t == 0x22) {
      has_ledge_or_stair = true;
    } else if (t >= 0x50 && t <= 0x5F) {
      has_interactable = true;
    } else if (t == 0x01 || t == 0x02 || t == 0x03 || t == 0x04) {
      has_solid = true;
    }
  }
  if (has_interactable) {
    return "props_interactable";
  }
  if (has_water) {
    return "water_shores";
  }
  if (has_ledge_or_stair) {
    return "cliffs_ledges";
  }
  if (has_solid) {
    return "structures_walls";
  }
  return "ground_paths";
}

bool MatchesSearchText(const Tile16InventoryEntry& entry,
                       std::string_view lower_needle) {
  if (lower_needle.empty()) {
    return true;
  }
  const std::string hex3 = absl::StrFormat("%03x", entry.tile_id);
  const std::string hex0x = absl::StrFormat("0x%03x", entry.tile_id);
  const std::string hex_dollar = absl::StrFormat("$%03x", entry.tile_id);
  if (hex3.find(lower_needle) != std::string::npos ||
      hex0x.find(lower_needle) != std::string::npos ||
      hex_dollar.find(lower_needle) != std::string::npos) {
    return true;
  }
  auto contains_ci = [lower_needle](const std::string& hay) {
    return !hay.empty() &&
           absl::AsciiStrToLower(hay).find(lower_needle) != std::string::npos;
  };
  if (contains_ci(entry.label) || contains_ci(entry.name) ||
      contains_ci(entry.category) || contains_ci(entry.subcategory) ||
      contains_ci(entry.terrain.name) || contains_ci(entry.terrain.entry_id)) {
    return true;
  }
  for (const auto& tag : entry.material_tags) {
    if (contains_ci(tag)) {
      return true;
    }
  }
  for (const auto& src : entry.pin_sources) {
    if (contains_ci(src)) {
      return true;
    }
  }
  return false;
}

const OverworldBlockset& ConstWorldBlockset(const Overworld& ow, int world) {
  return const_cast<Overworld&>(ow).GetMapTiles(world);
}

std::vector<int> ResolveSwapMapIds(const Overworld& ow,
                                   const Tile16SwapRequest& req) {
  const int map_count = ow.materialized_map_count();
  std::vector<int> map_ids;
  switch (req.scope) {
    case Tile16SwapScope::kSingleMap:
      if (req.target_map_id >= 0 && req.target_map_id < map_count) {
        map_ids.push_back(req.target_map_id);
      }
      break;
    case Tile16SwapScope::kWorld:
      for (int id = 0; id < map_count; ++id) {
        if (WorldForOverworldMap(id) == req.target_world &&
            (!req.selected_maps || req.selected_maps->count(id))) {
          map_ids.push_back(id);
        }
      }
      break;
    case Tile16SwapScope::kAllWorlds:
      map_ids.reserve(static_cast<size_t>(map_count));
      for (int id = 0; id < map_count; ++id) {
        map_ids.push_back(id);
      }
      break;
  }
  return map_ids;
}

int ResolveSwapWorldBank(const Overworld& ow, const Tile16SwapRequest& req) {
  if (req.scope == Tile16SwapScope::kSingleMap) {
    const int w = WorldForOverworldMap(req.target_map_id);
    return ow.HasDedicatedWorldTile16(w) ? w : 0;
  }
  if (req.scope == Tile16SwapScope::kWorld) {
    return ow.HasDedicatedWorldTile16(req.target_world) ? req.target_world : 0;
  }
  return ow.HasDedicatedWorldTile16(req.target_world) ? req.target_world : 0;
}

std::map<uint16_t, std::set<std::string>> CollectBankEventOverlayPins(
    const Overworld& ow, int world_bank) {
  std::map<uint16_t, std::set<std::string>> refs;
  const int map_count = static_cast<int>(ow.overworld_maps().size());
  for (int map_id = 0; map_id < map_count; ++map_id) {
    const int world = WorldForOverworldMap(map_id);
    const int map_bank = ow.HasDedicatedWorldTile16(world) ? world : 0;
    if (map_bank != world_bank) {
      continue;
    }
    const auto* map = ow.overworld_map(map_id);
    if (map == nullptr) {
      continue;
    }
    const std::string tag = absl::StrFormat("ov%02X", map_id);
    for (const auto& ov_tile : map->event_overlay().tiles) {
      refs[ov_tile.tile_id].insert(tag);
    }
  }
  return refs;
}

void InspectTileHazardsAndPins(
    const Overworld& ow, int world_bank, uint16_t tile_id,
    const Tile16Catalog* catalog,
    const std::map<uint16_t, std::set<std::string>>& external_pins,
    const std::map<uint16_t, std::set<std::string>>& overlay_pins,
    bool* out_pinned, bool* out_portal64, bool* out_minish65,
    std::vector<std::string>* out_pin_sources) {
  bool pinned = false;
  bool portal64 = false;
  bool minish65 = false;
  std::set<std::string> sources;

  const auto& defs = ow.tiles16_for_world(world_bank);
  if (tile_id < defs.size()) {
    const auto tt =
        ComputeTile16QuadrantTypes(defs[tile_id], ow.all_tiles_types());
    for (uint8_t t : tt) {
      if (t == kTileTypePortal64) {
        portal64 = true;
      }
      if (t == kTileTypeMinish65) {
        minish65 = true;
      }
    }
  }
  if (auto it = external_pins.find(tile_id); it != external_pins.end()) {
    pinned = true;
    sources.insert(it->second.begin(), it->second.end());
  }
  if (auto it = overlay_pins.find(tile_id); it != overlay_pins.end()) {
    pinned = true;
    sources.insert(it->second.begin(), it->second.end());
  }
  if (catalog != nullptr) {
    if (const auto* entry = catalog->Find(tile_id)) {
      if (entry->portal_flag) {
        portal64 = true;
      }
      if (entry->walkable_minish_only) {
        minish65 = true;
      }
      if (entry->pinned) {
        pinned = true;
        sources.insert(entry->pin_sources.begin(), entry->pin_sources.end());
        if (entry->pin_sources.empty()) {
          sources.insert("catalog");
        }
      }
    }
  }
  if (out_pinned)
    *out_pinned = pinned;
  if (out_portal64)
    *out_portal64 = portal64;
  if (out_minish65)
    *out_minish65 = minish65;
  if (out_pin_sources) {
    out_pin_sources->assign(sources.begin(), sources.end());
  }
}

}  // namespace

absl::StatusOr<Tile16Catalog> ParseTile16CatalogJson(
    std::string_view json_text, std::string_view source_path) {
  const auto root = nlohmann::json::parse(json_text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError(
        "Tile16 catalog must be a valid JSON object");
  }

  Tile16Catalog catalog;
  catalog.source_path = std::string(source_path);
  if (root.contains("schema_version") &&
      root["schema_version"].is_number_integer()) {
    catalog.schema_version = root["schema_version"].get<int>();
  }
  if (root.contains("world_scope") && root["world_scope"].is_string()) {
    catalog.world_scope = root["world_scope"].get<std::string>();
  }
  if (root.contains("oost_meta_snes") && root["oost_meta_snes"].is_string()) {
    catalog.oost_meta_snes = root["oost_meta_snes"].get<std::string>();
  }
  if (root.contains("tile16_bank_snes") &&
      root["tile16_bank_snes"].is_string()) {
    catalog.tile16_bank_snes = root["tile16_bank_snes"].get<std::string>();
  }
  if (root.contains("tile16_bank_pc") && root["tile16_bank_pc"].is_string()) {
    catalog.tile16_bank_pc = root["tile16_bank_pc"].get<std::string>();
  }

  if (root.contains("categories") && root["categories"].is_array()) {
    for (const auto& cat_obj : root["categories"]) {
      if (!cat_obj.is_object()) {
        continue;
      }
      Tile16CatalogCategory cat;
      if (cat_obj.contains("id") && cat_obj["id"].is_string()) {
        cat.id = cat_obj["id"].get<std::string>();
      }
      if (cat_obj.contains("label") && cat_obj["label"].is_string()) {
        cat.label = cat_obj["label"].get<std::string>();
      }
      if (cat_obj.contains("range_start")) {
        ParseHexOrIntU16(cat_obj["range_start"], &cat.range_start);
      }
      if (cat_obj.contains("range_end")) {
        ParseHexOrIntU16(cat_obj["range_end"], &cat.range_end);
      }
      if (cat_obj.contains("hazard_policy") &&
          cat_obj["hazard_policy"].is_string()) {
        cat.hazard_policy = cat_obj["hazard_policy"].get<std::string>();
      }
      if (!cat.id.empty()) {
        catalog.categories.push_back(std::move(cat));
      }
    }
  }

  if (root.contains("tiles") && root["tiles"].is_array()) {
    for (const auto& tile_obj : root["tiles"]) {
      if (!tile_obj.is_object() || !tile_obj.contains("tile16_id")) {
        continue;
      }
      Tile16CatalogEntry entry;
      if (!ParseHexOrIntU16(tile_obj["tile16_id"], &entry.tile16_id) ||
          entry.tile16_id >= kNumTile16Individual) {
        continue;
      }
      auto read_str = [&](const char* key, std::string* dst) {
        if (tile_obj.contains(key) && tile_obj[key].is_string()) {
          *dst = tile_obj[key].get<std::string>();
        }
      };
      auto read_bool = [&](const char* key, bool* dst) {
        if (tile_obj.contains(key) && tile_obj[key].is_boolean()) {
          *dst = tile_obj[key].get<bool>();
        }
      };
      read_str("category", &entry.category);
      read_str("subcategory", &entry.subcategory);
      read_str("name", &entry.name);
      read_str("yaze_label", &entry.yaze_label);
      read_str("interactive_kind", &entry.interactive_kind);
      read_str("palette_role", &entry.palette_role);
      read_str("art_source", &entry.art_source);
      if (entry.art_source.empty()) {
        read_str("art_sheet_source", &entry.art_source);
      }
      read_str("donor_provenance", &entry.donor_provenance);
      read_str("world_scope", &entry.world_scope);
      read_bool("walkable_gbc_link", &entry.walkable_gbc_link);
      read_bool("walkable_minish_only", &entry.walkable_minish_only);
      read_bool("portal_flag", &entry.portal_flag);
      read_bool("pinned", &entry.pinned);

      if (tile_obj.contains("tile_types_4quads") &&
          tile_obj["tile_types_4quads"].is_array() &&
          tile_obj["tile_types_4quads"].size() == 4) {
        bool all_ok = true;
        for (size_t q = 0; q < 4; ++q) {
          if (!ParseHexOrIntU8(tile_obj["tile_types_4quads"][q],
                               &entry.tile_types_4quads[q])) {
            all_ok = false;
          }
        }
        entry.has_tile_types = all_ok;
      }
      if (tile_obj.contains("pin_sources") &&
          tile_obj["pin_sources"].is_array()) {
        for (const auto& s : tile_obj["pin_sources"]) {
          if (s.is_string()) {
            entry.pin_sources.push_back(s.get<std::string>());
          }
        }
        if (!entry.pin_sources.empty()) {
          entry.pinned = true;
        }
      }
      if (tile_obj.contains("migrated_from_legacy_ids") &&
          tile_obj["migrated_from_legacy_ids"].is_array()) {
        for (const auto& legacy : tile_obj["migrated_from_legacy_ids"]) {
          uint16_t old_id = 0;
          if (ParseHexOrIntU16(legacy, &old_id)) {
            entry.migrated_from_legacy_ids.push_back(old_id);
          }
        }
      }
      if (tile_obj.contains("required_gfx_slots") &&
          tile_obj["required_gfx_slots"].is_array()) {
        for (const auto& slot : tile_obj["required_gfx_slots"]) {
          uint8_t slot_id = 0;
          if (ParseHexOrIntU8(slot, &slot_id)) {
            entry.required_gfx_slots.push_back(slot_id);
          }
        }
      }
      catalog.tiles[entry.tile16_id] = std::move(entry);
    }
  }

  return catalog;
}

absl::StatusOr<Tile16Catalog> LoadTile16CatalogFromFile(
    const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open Tile16 catalog file: %s", path));
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ParseTile16CatalogJson(ss.str(), path);
}

absl::StatusOr<Tile16InventoryReport> BuildTile16Inventory(
    const Overworld& overworld, const Tile16InventoryBuildOptions& options) {
  if (!overworld.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }

  const int target_world = options.selected_map_id.has_value()
                               ? WorldForOverworldMap(*options.selected_map_id)
                               : std::clamp(options.target_world, 0, 2);

  const auto& defs = overworld.tiles16_for_world(target_world);
  const int tile_count = static_cast<int>(defs.size());
  if (tile_count <= 0) {
    return absl::FailedPreconditionError("No Tile16 definitions loaded");
  }

  Tile16InventoryReport report;
  report.target_world = target_world;
  report.selected_map_id = options.selected_map_id;
  report.active_bank_label = overworld.Tile16BankLabelForWorld(target_world);
  report.oost_present =
      overworld.oost_header().has_value() && overworld.oost_header()->present;
  report.oost_world1_active = overworld.HasWorld1Tile16Bank();
  report.oost_world2_active = overworld.HasWorld2Tile16Bank();
  report.catalog_loaded =
      options.catalog != nullptr && !options.catalog->empty();
  if (report.catalog_loaded) {
    report.catalog_path = options.catalog->source_path;
  }
  report.total_tiles = tile_count;
  report.entries.resize(static_cast<size_t>(tile_count));

  // Per-tile map breakdown: tile_id -> vector of (map_id, count)
  std::vector<std::vector<std::pair<int, int>>> per_tile_maps(
      static_cast<size_t>(tile_count));

  const int map_count = overworld.materialized_map_count();
  std::vector<int> scratch_map_counts(static_cast<size_t>(tile_count), 0);
  std::vector<int> touched_ids;
  touched_ids.reserve(256);

  for (int map_id = 0; map_id < map_count; ++map_id) {
    const int world = WorldForOverworldMap(map_id);
    const int local_map = map_id % kNumMapsPerWorld;
    const int x0 = (local_map % 8) * 32;
    const int y0 = (local_map / 8) * 32;
    const auto& world_tiles = ConstWorldBlockset(overworld, world);
    const int x_end = std::min(x0 + 32, static_cast<int>(world_tiles.size()));
    touched_ids.clear();
    for (int x = x0; x < x_end; ++x) {
      const auto& col = world_tiles[x];
      const int y_end = std::min(y0 + 32, static_cast<int>(col.size()));
      for (int y = y0; y < y_end; ++y) {
        const uint16_t tid = col[y];
        if (tid < static_cast<uint16_t>(tile_count)) {
          if (scratch_map_counts[tid] == 0) {
            touched_ids.push_back(tid);
          }
          ++scratch_map_counts[tid];
        }
      }
    }
    const bool is_selected_map = options.selected_map_id.has_value() &&
                                 *options.selected_map_id == map_id;
    for (int tid : touched_ids) {
      const int c = scratch_map_counts[tid];
      scratch_map_counts[tid] = 0;
      auto& entry = report.entries[tid];
      entry.total_count += c;
      entry.world_counts[world] += c;
      if (is_selected_map) {
        entry.selected_map_count += c;
      }
      ++entry.distinct_map_count;
      per_tile_maps[tid].emplace_back(map_id, c);
    }
  }

  auto tile_types = overworld.all_tiles_types();
  auto effective_defs = options.selected_map_id
                            ? overworld.Tiles16ForMap(*options.selected_map_id)
                            : std::vector<gfx::Tile16>{};
  if (options.selected_map_id) {
    if (auto types = overworld.GetTile8CollisionTypes(*options.selected_map_id);
        types.ok())
      tile_types = *types;
  }
  const int target_bank =
      overworld.HasDedicatedWorldTile16(target_world) ? target_world : 0;
  const auto overlay_pins = CollectBankEventOverlayPins(overworld, target_bank);
  const bool apply_catalog_to_world =
      options.catalog != nullptr &&
      (options.catalog->world_scope.empty() ||
       options.catalog->world_scope != "abyss_world1" || target_world == 1);

  for (int id = 0; id < tile_count; ++id) {
    auto& entry = report.entries[id];
    entry.tile_id = static_cast<uint16_t>(id);
    const gfx::Tile16& def =
        effective_defs.empty() ? defs[id] : effective_defs[id];
    entry.is_blank_def = IsBlankTile16(def);
    entry.tile_types = ComputeTile16QuadrantTypes(def, tile_types);

    int count_65 = 0;
    for (uint8_t tt : entry.tile_types) {
      if (tt == kTileTypePortal64) {
        entry.hazard_portal_64 = true;
      }
      if (tt == kTileTypeMinish65) {
        entry.hazard_minish_65 = true;
        ++count_65;
      }
    }
    entry.hazard_minish_mixed = (count_65 > 0 && count_65 < 4);

    // Merge external ASM/overlay pins and live MapEventOverlay references
    std::set<std::string> merged_pins;
    if (auto it = options.external_pins.find(entry.tile_id);
        it != options.external_pins.end()) {
      entry.asm_pinned = true;
      merged_pins.insert(it->second.begin(), it->second.end());
    }
    if (auto it = overlay_pins.find(entry.tile_id); it != overlay_pins.end()) {
      entry.asm_pinned = true;
      merged_pins.insert(it->second.begin(), it->second.end());
    }

    // Apply catalog entry if available
    if (apply_catalog_to_world) {
      if (const auto* cat_entry = options.catalog->Find(entry.tile_id)) {
        entry.from_catalog = true;
        ++report.catalog_matched_tiles;
        entry.category = cat_entry->category;
        entry.subcategory = cat_entry->subcategory;
        entry.name = cat_entry->name;
        entry.label = !cat_entry->yaze_label.empty() ? cat_entry->yaze_label
                                                     : cat_entry->name;
        if (cat_entry->portal_flag) {
          entry.hazard_portal_64 = true;
        }
        if (cat_entry->walkable_minish_only) {
          entry.hazard_minish_65 = true;
        }
        if (cat_entry->pinned) {
          entry.asm_pinned = true;
          merged_pins.insert(cat_entry->pin_sources.begin(),
                             cat_entry->pin_sources.end());
          if (cat_entry->pin_sources.empty()) {
            merged_pins.insert("catalog");
          }
        }
        entry.required_gfx_slots = cat_entry->required_gfx_slots;
      } else if (!options.catalog->categories.empty()) {
        for (const auto& cat : options.catalog->categories) {
          if (entry.tile_id >= cat.range_start &&
              entry.tile_id <= cat.range_end) {
            entry.category = cat.id;
            break;
          }
        }
      }
    }

    if (entry.category.empty()) {
      entry.category =
          InferHeuristicCategory(def, entry.tile_types, entry.hazard_portal_64,
                                 entry.hazard_minish_65);
    }
    if (entry.label.empty()) {
      entry.label = absl::StrFormat("Tile $%03X", entry.tile_id);
    }
    entry.pin_sources.assign(merged_pins.begin(), merged_pins.end());

    if (options.terrain_by_tile != nullptr) {
      if (auto it = options.terrain_by_tile->find(entry.tile_id);
          it != options.terrain_by_tile->end()) {
        entry.has_terrain = true;
        entry.terrain = it->second;
        entry.material_tags = it->second.tags;
        if (!it->second.name.empty() &&
            (entry.label.empty() ||
             entry.label == absl::StrFormat("Tile $%03X", entry.tile_id))) {
          entry.label = it->second.name;
        }
        ++report.terrain_matched_tiles;
        for (const auto& tag : entry.material_tags) {
          ++report.material_tag_counts[tag];
        }
      }
    }

    // Sort top maps descending by count
    auto& maps_vec = per_tile_maps[id];
    std::sort(
        maps_vec.begin(), maps_vec.end(), [](const auto& a, const auto& b) {
          return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
    if (options.max_top_maps > 0 &&
        static_cast<int>(maps_vec.size()) > options.max_top_maps) {
      maps_vec.resize(static_cast<size_t>(options.max_top_maps));
    }
    entry.top_maps = std::move(maps_vec);

    // Update summary metrics (scope-sensitive for world-isolated banks!).
    // Sum only worlds that share `target_bank`: e.g. when both W1 and W2 are
    // dedicated, World 0 counts only Light World maps ($00..$3F).
    int effective_count = 0;
    for (int w = 0; w < 3; ++w) {
      const int bank = overworld.HasDedicatedWorldTile16(w) ? w : 0;
      if (bank == target_bank) {
        effective_count += entry.world_counts[w];
      }
    }
    if (effective_count > 0) {
      ++report.used_tiles;
      if (effective_count == 1 && !entry.asm_pinned) {
        ++report.single_use_tiles;
      }
    } else if (!entry.asm_pinned) {
      ++report.unused_tiles;
    }
    if (entry.asm_pinned) {
      ++report.pinned_tiles;
    }
    if (entry.hazard_portal_64) {
      ++report.portal_64_tiles;
    }
    if (entry.hazard_minish_65) {
      ++report.minish_65_tiles;
    }
    ++report.category_counts[entry.category];
  }

  report.terrain_catalog_loaded =
      options.terrain_by_tile != nullptr && !options.terrain_by_tile->empty();
  for (const auto& [cat, count] : report.category_counts) {
    (void)count;
    report.available_categories.push_back(cat);
  }
  for (const auto& [tag, count] : report.material_tag_counts) {
    (void)count;
    report.available_material_tags.push_back(tag);
  }
  return report;
}

std::vector<int> FilterAndSortTile16Inventory(
    const Tile16InventoryReport& report, const Tile16InventoryQuery& query) {
  const std::string lower_search = absl::AsciiStrToLower(query.search_text);
  std::vector<int> indices;
  indices.reserve(report.entries.size());

  for (int i = 0; i < static_cast<int>(report.entries.size()); ++i) {
    const auto& entry = report.entries[i];
    const int count = entry.CountForScope(query.scope);

    switch (query.usage) {
      case Tile16InventoryUsageFilter::kUsedOnly:
        if (count <= 0)
          continue;
        break;
      case Tile16InventoryUsageFilter::kUnusedOnly:
        if (count != 0)
          continue;
        break;
      case Tile16InventoryUsageFilter::kSingleUse:
        if (count != 1)
          continue;
        break;
      case Tile16InventoryUsageFilter::kAll:
        break;
    }

    if (!query.category.empty() && entry.category != query.category) {
      continue;
    }

    if (!query.material_tag.empty()) {
      const auto& tags = entry.material_tags;
      if (std::find(tags.begin(), tags.end(), query.material_tag) ==
          tags.end()) {
        continue;
      }
    }

    switch (query.duplicates) {
      case Tile16DuplicateFilter::kDuplicatesOnly:
        if (!entry.in_duplicate_group) {
          continue;
        }
        break;
      case Tile16DuplicateFilter::kRetireableOnly:
        if (!entry.is_retireable_duplicate) {
          continue;
        }
        break;
      case Tile16DuplicateFilter::kAny:
        break;
    }

    switch (query.hazard) {
      case Tile16HazardFilter::kAnyHazard:
        if (!entry.hazard_portal_64 && !entry.hazard_minish_65)
          continue;
        break;
      case Tile16HazardFilter::kPortal64Only:
        if (!entry.hazard_portal_64)
          continue;
        break;
      case Tile16HazardFilter::kMinish65Only:
        if (!entry.hazard_minish_65)
          continue;
        break;
      case Tile16HazardFilter::kCleanOnly:
        if (entry.hazard_portal_64 || entry.hazard_minish_65)
          continue;
        break;
      case Tile16HazardFilter::kAny:
        break;
    }

    switch (query.pin) {
      case Tile16PinFilter::kPinnedOnly:
        if (!entry.asm_pinned)
          continue;
        break;
      case Tile16PinFilter::kUnpinnedOnly:
        if (entry.asm_pinned)
          continue;
        break;
      case Tile16PinFilter::kAny:
        break;
    }

    if (!MatchesSearchText(entry, lower_search)) {
      continue;
    }

    indices.push_back(i);
  }

  auto cmp = [&](int lhs_idx, int rhs_idx) {
    const auto& a = report.entries[lhs_idx];
    const auto& b = report.entries[rhs_idx];
    const int ca = a.CountForScope(query.scope);
    const int cb = b.CountForScope(query.scope);
    switch (query.sort) {
      case Tile16InventorySort::kFreqHighToLow:
        return ca != cb ? ca > cb : a.tile_id < b.tile_id;
      case Tile16InventorySort::kFreqLowToHigh:
        return ca != cb ? ca < cb : a.tile_id < b.tile_id;
      case Tile16InventorySort::kUnusedFirst: {
        const bool a_unused = (ca == 0);
        const bool b_unused = (cb == 0);
        if (a_unused != b_unused) {
          return a_unused;
        }
        return ca != cb ? ca < cb : a.tile_id < b.tile_id;
      }
      case Tile16InventorySort::kTileIdAsc:
      default:
        return a.tile_id < b.tile_id;
    }
  };
  std::sort(indices.begin(), indices.end(), cmp);
  return indices;
}

void AttachTile16DuplicateSummaries(
    Tile16InventoryReport* report,
    std::vector<Tile16DuplicateGroupSummary> groups) {
  if (report == nullptr) {
    return;
  }
  for (auto& entry : report->entries) {
    entry.in_duplicate_group = false;
    entry.is_duplicate_canonical = false;
    entry.is_retireable_duplicate = false;
    entry.duplicate_same_tile_types = true;
    entry.duplicate_canonical_id = 0;
  }
  report->duplicate_groups = std::move(groups);
  for (const auto& group : report->duplicate_groups) {
    for (uint16_t id : group.member_ids) {
      if (id >= report->entries.size()) {
        continue;
      }
      auto& entry = report->entries[id];
      entry.in_duplicate_group = true;
      entry.duplicate_canonical_id = group.canonical_id;
      entry.duplicate_same_tile_types = group.same_tile_types;
      if (id == group.canonical_id) {
        entry.is_duplicate_canonical = true;
      }
    }
    for (uint16_t id : group.retireable_ids) {
      if (id >= report->entries.size()) {
        continue;
      }
      report->entries[id].is_retireable_duplicate = true;
      report->entries[id].in_duplicate_group = true;
      report->entries[id].duplicate_canonical_id = group.canonical_id;
      report->entries[id].duplicate_same_tile_types = group.same_tile_types;
    }
  }
}

absl::StatusOr<int> PackWorld1Tile16Catalog(
    Overworld& ow, const Tile16Catalog& catalog,
    const std::map<uint16_t, std::set<std::string>>& pins) {
  if (!ow.HasDedicatedWorldTile16(1) || catalog.world_scope != "abyss_world1")
    return absl::InvalidArgumentError("Requires World 1 and an Abyss catalog");
  auto& grid = ow.GetMapTiles(1);
  auto& defs = *ow.mutable_tiles16_for_world(1);
  // GetMapTiles has a 512-square backing store. Only 8x8 physical
  // pages of 32x32 Tile16s belong to the world.
  constexpr size_t side = 8 * 32;
  if (defs.size() != 4096 || grid.size() < side)
    return absl::FailedPreconditionError("Incomplete Abyss data");
  std::set<uint16_t> used, fixed;
  for (size_t x = 0; x < side; ++x) {
    const auto& col = grid[x];
    if (col.size() < side)
      return absl::FailedPreconditionError("Incomplete Abyss column");
    used.insert(col.begin(), col.begin() + side);
  }
  for (const auto& pin : pins)
    fixed.insert(pin.first);
  for (const auto& pin : CollectBankEventOverlayPins(ow, 1))
    fixed.insert(pin.first);
  for (const auto& [id, row] : catalog.tiles)
    if (row.pinned)
      fixed.insert(id);
  std::vector<gfx::Tile16> next(defs.size());
  std::map<uint16_t, uint16_t> mapping;
  for (auto id : fixed) {
    if (id >= defs.size())
      return absl::OutOfRangeError("Invalid pinned tile");
    next[id] = defs[id];
    mapping[id] = id;
  }
  std::map<std::string, std::pair<int, int>> bands;
  for (const auto& row : catalog.categories) {
    if (row.range_end >= defs.size() || row.range_start > row.range_end ||
        !bands.emplace(row.id, std::make_pair(row.range_start, row.range_end))
             .second)
      return absl::InvalidArgumentError("Invalid catalog category");
  }
  auto occupied = fixed;
  for (auto id : used) {
    if (id >= defs.size())
      return absl::OutOfRangeError("Invalid world tile");
    if (fixed.count(id))
      continue;
    const auto* row = catalog.Find(id);
    if (!row || !bands.count(row->category))
      return absl::FailedPreconditionError(
          absl::StrFormat("No category for 0x%03X", id));
    auto& [slot, last] = bands.at(row->category);
    while (slot <= last && occupied.count(slot))
      ++slot;
    if (slot > last)
      return absl::ResourceExhaustedError("No free slot in " + row->category);
    next[slot] = defs[id];
    mapping[id] = slot;
    occupied.insert(slot++);
  }
  for (size_t x = 0; x < side; ++x)
    for (size_t y = 0; y < side; ++y)
      grid[x][y] = mapping.at(grid[x][y]);
  defs.swap(next);
  return static_cast<int>(used.size());
}

static bool SwapsBothReferences(Tile16SwapMode mode) {
  return mode == Tile16SwapMode::kSwapBoth ||
         mode == Tile16SwapMode::kSwapReferencesOnly;
}

absl::StatusOr<Tile16SwapPreview> PreviewTile16Swap(
    const Overworld& overworld, const Tile16SwapRequest& request) {
  if (!overworld.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (request.tile_a == request.tile_b) {
    return absl::InvalidArgumentError(
        "Source Tile16 A and target Tile16 B must be different");
  }

  const bool page_replace = request.mode == Tile16SwapMode::kReplaceOnPage;
  const bool modifies_defs =
      (request.mode == Tile16SwapMode::kSwapBoth ||
       request.mode == Tile16SwapMode::kSwapDefinitionsOnly ||
       request.mode == Tile16SwapMode::kRelocate);
  const bool modifies_cells =
      page_replace || (SwapsBothReferences(request.mode) ||
                       request.mode == Tile16SwapMode::kRemapReferences ||
                       request.mode == Tile16SwapMode::kRelocate);

  if (request.scope == Tile16SwapScope::kSingleMap &&
      (request.target_map_id < 0 ||
       request.target_map_id >= overworld.materialized_map_count())) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Target map 0x%02X is out of range", request.target_map_id));
  }
  if (request.scope == Tile16SwapScope::kWorld &&
      (request.target_world < 0 || request.target_world > 2)) {
    return absl::InvalidArgumentError("Target world must be 0, 1, or 2");
  }
  if (request.scope == Tile16SwapScope::kAllWorlds && modifies_defs &&
      (overworld.HasWorld1Tile16Bank() || overworld.HasWorld2Tile16Bank())) {
    return absl::InvalidArgumentError(
        "Dedicated OOST v1 per-world Tile16 bank is active: scope definition "
        "swaps to a specific world (--scope=world --world=0|1|2) to prevent "
        "cross-bank mismatch");
  }

  if (request.selected_maps) {
    if (request.scope != Tile16SwapScope::kWorld ||
        request.selected_maps->empty() ||
        (request.mode != Tile16SwapMode::kRemapReferences &&
         request.mode != Tile16SwapMode::kSwapReferencesOnly)) {
      return absl::InvalidArgumentError(
          "--maps requires a nonempty world subset with remap or swap-refs");
    }
    for (int id : *request.selected_maps) {
      if (id < 0 || id >= overworld.materialized_map_count() ||
          WorldForOverworldMap(id) != request.target_world) {
        return absl::InvalidArgumentError("Selected map outside target world");
      }
    }
  }
  if (request.reject_hazard_target &&
      (request.mode != Tile16SwapMode::kRemapReferences ||
       request.scope == Tile16SwapScope::kAllWorlds)) {
    return absl::InvalidArgumentError(
        "--reject-hazard-target requires a single-world remap");
  }

  const int world_bank = ResolveSwapWorldBank(overworld, request);
  const auto& defs = overworld.tiles16_for_world(world_bank);
  if (request.tile_a >= defs.size() || request.tile_b >= defs.size()) {
    return absl::OutOfRangeError(
        absl::StrFormat("Tile16 ID out of range (max 0x%03X)",
                        static_cast<unsigned>(defs.size() - 1)));
  }

  Tile16SwapPreview preview;
  preview.tile_a = request.tile_a;
  preview.tile_b = request.tile_b;
  preview.mode = request.mode;
  preview.scope = request.scope;
  preview.target_world_bank = world_bank;
  preview.target_bank_label = overworld.Tile16BankLabelForWorld(world_bank);
  preview.modifies_definitions = modifies_defs;
  preview.modifies_map_cells = modifies_cells;

  const auto overlay_pins = CollectBankEventOverlayPins(overworld, world_bank);
  std::vector<std::string> pin_a_sources, pin_b_sources;
  InspectTileHazardsAndPins(
      overworld, world_bank, request.tile_a, request.catalog,
      request.external_pins, overlay_pins, &preview.tile_a_pinned,
      &preview.tile_a_hazard_64, &preview.tile_a_hazard_65, &pin_a_sources);
  InspectTileHazardsAndPins(
      overworld, world_bank, request.tile_b, request.catalog,
      request.external_pins, overlay_pins, &preview.tile_b_pinned,
      &preview.tile_b_hazard_64, &preview.tile_b_hazard_65, &pin_b_sources);

  if (request.reject_hazard_target &&
      (preview.tile_b_hazard_64 || preview.tile_b_hazard_65)) {
    return absl::FailedPreconditionError("Replacement contains $64/$65 hazard");
  }

  if (page_replace) {
    const auto& layout = overworld.descriptor_layout();
    if (request.scope != Tile16SwapScope::kSingleMap ||
        request.target_map_id < 0x80 || layout.revision != 5) {
      return absl::FailedPreconditionError(
          "Select one native revision-5 special-world page");
    }
    const auto table = std::find_if(
        layout.entries.begin(), layout.entries.end(), [](const auto& row) {
          return row.id == rom::kNativePageTile16TableId;
        });
    if (table == layout.entries.end() ||
        overworld.page_tile16().size() >= table->count)
      return absl::FailedPreconditionError(
          "No space for another page-local Tile16 definition");
    if (overworld.HasPageTile16Override(request.target_map_id, request.tile_b))
      return absl::AlreadyExistsError(
          "B already has an authored definition on this page");
    if (preview.tile_b_pinned)
      return absl::FailedPreconditionError(absl::StrCat(
          "B is reserved by ", absl::StrJoin(pin_b_sources, ", ")));
    preview.target_bank_label =
        absl::StrFormat("Page $%02X", request.target_map_id);
  }

  // Count global target-B references in the same bank (to warn on Relocate
  // overwrite of an in-use slot).
  const int map_count = overworld.materialized_map_count();
  for (int map_id = 0; map_id < map_count; ++map_id) {
    const int world = WorldForOverworldMap(map_id);
    const int map_bank = overworld.HasDedicatedWorldTile16(world) ? world : 0;
    if (!page_replace && map_bank != world_bank) {
      continue;
    }
    const int local_map = map_id % kNumMapsPerWorld;
    const int x0 = (local_map % 8) * 32;
    const int y0 = (local_map / 8) * 32;
    const auto& world_tiles = ConstWorldBlockset(overworld, world);
    const int x_end = std::min(x0 + 32, static_cast<int>(world_tiles.size()));
    for (int x = x0; x < x_end; ++x) {
      const auto& col = world_tiles[x];
      const int y_end = std::min(y0 + 32, static_cast<int>(col.size()));
      for (int y = y0; y < y_end; ++y) {
        if (col[y] == request.tile_b) {
          ++preview.target_b_global_refs;
        }
      }
    }
  }

  // Count affected cells in requested scope.
  if (modifies_cells) {
    const auto map_ids = ResolveSwapMapIds(overworld, request);
    for (int map_id : map_ids) {
      const int world = WorldForOverworldMap(map_id);
      const int local_map = map_id % kNumMapsPerWorld;
      const int x0 = (local_map % 8) * 32;
      const int y0 = (local_map / 8) * 32;
      const auto& world_tiles = ConstWorldBlockset(overworld, world);
      const int x_end = std::min(x0 + 32, static_cast<int>(world_tiles.size()));
      int map_changed = 0;
      for (int x = x0; x < x_end; ++x) {
        const auto& col = world_tiles[x];
        const int y_end = std::min(y0 + 32, static_cast<int>(col.size()));
        for (int y = y0; y < y_end; ++y) {
          const uint16_t tid = col[y];
          if ((tid == request.tile_a ||
               (SwapsBothReferences(request.mode) && tid == request.tile_b)) &&
              preview.first_placements.size() < 8)
            preview.first_placements.push_back({map_id, x - x0, y - y0});
          if (tid == request.tile_a) {
            ++preview.affected_a_cells;
            ++map_changed;
          } else if (SwapsBothReferences(request.mode) &&
                     tid == request.tile_b) {
            ++preview.affected_b_cells;
            ++map_changed;
          }
        }
      }
      if (map_changed > 0) {
        preview.affected_maps.emplace_back(map_id, map_changed);
      }
    }
    preview.total_affected_cells =
        preview.affected_a_cells + preview.affected_b_cells;
  }

  if (page_replace) {
    if (preview.target_b_global_refs != 0)
      return absl::FailedPreconditionError(
          "B already has map placements. Choose an unused ID.");
    if (!preview.total_affected_cells)
      return absl::FailedPreconditionError("A has no placements on this page");
    return preview;
  }

  // Warnings & safety guards
  // Every swap mode mutates Tile16 A (either changing its definition or
  // remapping/relocating its map cells without rewriting event_overlay streams
  // or ASM pins). Bidirectional swaps also mutate B references.
  const bool mutates_a = true;
  const bool mutates_b =
      (SwapsBothReferences(request.mode) ||
       request.mode == Tile16SwapMode::kSwapDefinitionsOnly ||
       request.mode == Tile16SwapMode::kRelocate);

  if (preview.tile_a_pinned && mutates_a) {
    preview.has_pin_warning = true;
    preview.requires_force = true;
    preview.warnings.push_back(absl::StrFormat(
        "ASM-PINNED: Tile16 0x%03X would be mutated (pinned by: %s)",
        request.tile_a,
        pin_a_sources.empty() ? "ASM/event_overlay"
                              : absl::StrJoin(pin_a_sources, ", ")));
  }
  if (preview.tile_b_pinned && mutates_b) {
    preview.has_pin_warning = true;
    preview.requires_force = true;
    preview.warnings.push_back(absl::StrFormat(
        "ASM-PINNED: Tile16 0x%03X would be modified (pinned by: "
        "%s)",
        request.tile_b,
        pin_b_sources.empty() ? "ASM/event_overlay"
                              : absl::StrJoin(pin_b_sources, ", ")));
  }
  if (request.mode == Tile16SwapMode::kRelocate &&
      preview.target_b_global_refs > 0) {
    preview.has_overwrite_warning = true;
    preview.requires_force = true;
    preview.warnings.push_back(absl::StrFormat(
        "OVERWRITE: Relocate target 0x%03X is currently placed %d times in %s",
        request.tile_b, preview.target_b_global_refs,
        preview.target_bank_label));
  }
  if (request.mode == Tile16SwapMode::kSwapBoth &&
      request.scope == Tile16SwapScope::kSingleMap) {
    preview.warnings.push_back(absl::StrFormat(
        "SCOPE NOTE: Swapping definitions in %s affects ALL maps sharing this "
        "bank, while map references only swap on map 0x%02X",
        preview.target_bank_label, request.target_map_id));
  }
  if (preview.tile_a_hazard_64 || preview.tile_b_hazard_64) {
    preview.has_hazard_warning = true;
    preview.warnings.push_back(absl::StrFormat(
        "HAZARD ($64 Portal): %s%s carries Minish Portal collision ($64)",
        preview.tile_a_hazard_64 ? absl::StrFormat("0x%03X ", request.tile_a)
                                 : "",
        preview.tile_b_hazard_64 ? absl::StrFormat("0x%03X", request.tile_b)
                                 : ""));
  }
  if (preview.tile_a_hazard_65 || preview.tile_b_hazard_65) {
    preview.has_hazard_warning = true;
    preview.warnings.push_back(absl::StrFormat(
        "HAZARD ($65 Minish): %s%s carries Minish-only bridge/corner "
        "collision ($65)",
        preview.tile_a_hazard_65 ? absl::StrFormat("0x%03X ", request.tile_a)
                                 : "",
        preview.tile_b_hazard_65 ? absl::StrFormat("0x%03X", request.tile_b)
                                 : ""));
  }

  return preview;
}

absl::StatusOr<Tile16SwapUndoRecord> ApplyTile16Swap(
    Overworld* overworld, const Tile16SwapRequest& request) {
  if (overworld == nullptr || !overworld->is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  ASSIGN_OR_RETURN(const auto preview, PreviewTile16Swap(*overworld, request));
  if (preview.has_pin_warning && !request.allow_pinned) {
    return absl::FailedPreconditionError(
        "Refused: operation mutates a pinned or event-overlay Tile16 "
        "(pass allow_pinned / --allow-pinned to override)");
  }
  if (preview.has_overwrite_warning && !request.allow_overwrite_used_target) {
    return absl::FailedPreconditionError(
        "Refused: relocate target Tile16 is already placed on maps "
        "(pass allow_overwrite_used_target / --force to override)");
  }

  Tile16SwapUndoRecord record;
  record.world_bank = preview.target_world_bank;
  record.definitions_changed = preview.modifies_definitions;
  record.tile_a = request.tile_a;
  record.tile_b = request.tile_b;

  auto* defs = overworld->mutable_tiles16_for_world(record.world_bank);
  record.before_def_a = (*defs)[request.tile_a];
  record.before_def_b = (*defs)[request.tile_b];
  record.after_def_a = record.before_def_a;
  record.after_def_b = record.before_def_b;

  if (request.mode == Tile16SwapMode::kSwapBoth ||
      request.mode == Tile16SwapMode::kSwapDefinitionsOnly) {
    record.after_def_a = record.before_def_b;
    record.after_def_b = record.before_def_a;
  } else if (request.mode == Tile16SwapMode::kRelocate) {
    record.after_def_b = record.before_def_a;
    if (request.clear_source_on_relocate) {
      record.after_def_a = gfx::Tile16();
      SyncTile16TilesInfo(&record.after_def_a);
    }
  }

  if (request.mode == Tile16SwapMode::kReplaceOnPage) {
    const auto source =
        overworld
            ->FindPageTile16Definition(request.target_map_id, request.tile_a)
            .value_or(record.before_def_a);
    record.added_page_row = rom::NativePageTile16Definition{
        static_cast<uint16_t>(request.target_map_id),
        request.tile_b,
        {gfx::TileInfoToWord(source.tile0_), gfx::TileInfoToWord(source.tile1_),
         gfx::TileInfoToWord(source.tile2_),
         gfx::TileInfoToWord(source.tile3_)}};
  }
  if (preview.modifies_map_cells) {
    std::set<int> touched_maps;
    const auto map_ids = ResolveSwapMapIds(*overworld, request);
    for (int map_id : map_ids) {
      const int world = WorldForOverworldMap(map_id);
      const int local_map = map_id % kNumMapsPerWorld;
      const int x0 = (local_map % 8) * 32;
      const int y0 = (local_map / 8) * 32;
      auto& world_tiles = overworld->GetMapTiles(world);
      const int x_end = std::min(x0 + 32, static_cast<int>(world_tiles.size()));
      for (int x = x0; x < x_end; ++x) {
        auto& col = world_tiles[x];
        const int y_end = std::min(y0 + 32, static_cast<int>(col.size()));
        for (int y = y0; y < y_end; ++y) {
          const uint16_t cur = col[y];
          uint16_t next = cur;
          if (cur == request.tile_a) {
            next = request.tile_b;
          } else if (SwapsBothReferences(request.mode) &&
                     cur == request.tile_b) {
            next = request.tile_a;
          }
          if (next != cur) {
            record.cell_changes.push_back({world, map_id, x, y, cur, next});
            touched_maps.insert(map_id);
          }
        }
      }
    }
    record.affected_map_ids.assign(touched_maps.begin(), touched_maps.end());
  }

  record.description =
      absl::StrFormat("%s Tile16 0x%03X %s 0x%03X (%zu cells)",
                      Tile16SwapModeName(request.mode), request.tile_a,
                      (SwapsBothReferences(request.mode) ||
                       request.mode == Tile16SwapMode::kSwapDefinitionsOnly)
                          ? "<->"
                          : "->",
                      request.tile_b, record.cell_changes.size());

  RETURN_IF_ERROR(RedoTile16Swap(overworld, record));
  return record;
}

namespace {
absl::Status ChangePageRow(Overworld* overworld,
                           const rom::NativePageTile16Definition& row,
                           bool add) {
  std::vector<rom::NativePageTile16Definition> rows;
  bool found = false;
  for (const auto& current : overworld->page_tile16()) {
    if (current.map_id != row.map_id)
      continue;
    if (current.tile_id == row.tile_id) {
      if (add || current != row)
        return absl::FailedPreconditionError(
            "The target page definition changed");
      found = true;
    } else {
      rows.push_back(current);
    }
  }
  if (add)
    rows.push_back(row);
  else if (!found)
    return absl::FailedPreconditionError(
        "The target page definition is missing");
  return overworld->ImportPageTile16(std::array{row.map_id}, rows);
}
}  // namespace

absl::Status UndoTile16Swap(Overworld* overworld,
                            const Tile16SwapUndoRecord& record) {
  if (overworld == nullptr || !overworld->is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (record.added_page_row)
    RETURN_IF_ERROR(ChangePageRow(overworld, *record.added_page_row, false));
  if (record.definitions_changed) {
    auto* defs = overworld->mutable_tiles16_for_world(record.world_bank);
    if (record.tile_a >= defs->size() || record.tile_b >= defs->size()) {
      return absl::OutOfRangeError("Tile16 undo definition out of range");
    }
    (*defs)[record.tile_a] = record.before_def_a;
    (*defs)[record.tile_b] = record.before_def_b;
  }
  for (const auto& delta : record.cell_changes) {
    auto& world_tiles = overworld->GetMapTiles(delta.world);
    if (delta.x >= 0 && delta.x < static_cast<int>(world_tiles.size()) &&
        delta.y >= 0 &&
        delta.y < static_cast<int>(world_tiles[delta.x].size())) {
      world_tiles[delta.x][delta.y] = delta.old_tile_id;
    }
  }
  overworld->ClearGraphicsConfigCache();
  return absl::OkStatus();
}

absl::Status RedoTile16Swap(Overworld* overworld,
                            const Tile16SwapUndoRecord& record) {
  if (overworld == nullptr || !overworld->is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  if (record.added_page_row)
    RETURN_IF_ERROR(ChangePageRow(overworld, *record.added_page_row, true));
  if (record.definitions_changed) {
    auto* defs = overworld->mutable_tiles16_for_world(record.world_bank);
    if (record.tile_a >= defs->size() || record.tile_b >= defs->size()) {
      return absl::OutOfRangeError("Tile16 redo definition out of range");
    }
    (*defs)[record.tile_a] = record.after_def_a;
    (*defs)[record.tile_b] = record.after_def_b;
  }
  for (const auto& delta : record.cell_changes) {
    auto& world_tiles = overworld->GetMapTiles(delta.world);
    if (delta.x >= 0 && delta.x < static_cast<int>(world_tiles.size()) &&
        delta.y >= 0 &&
        delta.y < static_cast<int>(world_tiles[delta.x].size())) {
      world_tiles[delta.x][delta.y] = delta.new_tile_id;
    }
  }
  overworld->ClearGraphicsConfigCache();
  return absl::OkStatus();
}

const char* Tile16SwapModeName(Tile16SwapMode mode) {
  switch (mode) {
    case Tile16SwapMode::kSwapBoth:
      return "Swap Defs + Refs";
    case Tile16SwapMode::kSwapDefinitionsOnly:
      return "Swap Defs Only";
    case Tile16SwapMode::kSwapReferencesOnly:
      return "Swap Refs Only";
    case Tile16SwapMode::kRemapReferences:
      return "Remap Refs";
    case Tile16SwapMode::kRelocate:
      return "Relocate";
    case Tile16SwapMode::kReplaceOnPage:
      return "Replace on page";
  }
  return "Swap";
}

const char* Tile16SwapScopeName(Tile16SwapScope scope) {
  switch (scope) {
    case Tile16SwapScope::kSingleMap:
      return "Current Map";
    case Tile16SwapScope::kWorld:
      return "Current World";
    case Tile16SwapScope::kAllWorlds:
      return "All Worlds";
  }
  return "World";
}

const char* Tile16InventoryScopeName(Tile16InventoryScope scope) {
  switch (scope) {
    case Tile16InventoryScope::kGlobal:
      return "Global";
    case Tile16InventoryScope::kWorld0:
      return "Light World";
    case Tile16InventoryScope::kWorld1:
      return "Eon Abyss (DW)";
    case Tile16InventoryScope::kWorld2:
      return "Special World";
    case Tile16InventoryScope::kSelectedMap:
      return "Current Map";
  }
  return "Global";
}

const char* Tile16InventorySortName(Tile16InventorySort sort) {
  switch (sort) {
    case Tile16InventorySort::kFreqHighToLow:
      return "Freq High -> Low";
    case Tile16InventorySort::kFreqLowToHigh:
      return "Freq Low -> High";
    case Tile16InventorySort::kUnusedFirst:
      return "Unused (0-ref) First";
    case Tile16InventorySort::kTileIdAsc:
      return "Tile ID";
  }
  return "Freq High -> Low";
}

}  // namespace yaze::zelda3
