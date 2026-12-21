#include "zelda3/overworld/overworld_collision_audit.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "zelda3/common.h"
#include "zelda3/overworld/oracle_contact.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

using OrderedJson = nlohmann::ordered_json;

constexpr const char* kCollisionRulesSchema =
    "yaze.overworld_collision_rules.v1";
constexpr int kTilesPerAxis = 32;
constexpr int kMapsPerWorld = 0x40;
constexpr int kGridCols = 8;

constexpr std::array<const char*, kOverworldCollisionCategoryCount>
    kCategoryKeys = {
        "walkable", "stairs", "shallow_water", "deep_water", "rough_water",
        "ledge",    "pit",    "interactive",   "solid",      "unknown",
};

constexpr std::array<std::array<float, 4>, kOverworldCollisionCategoryCount>
    kDefaultCategoryColors = {{
        {0.18f, 0.80f, 0.32f, 0.65f},  // kWalkable
        {0.08f, 0.92f, 0.96f, 1.00f},  // kStairs
        {0.25f, 0.68f, 0.98f, 1.00f},  // kShallowWater
        {0.10f, 0.34f, 0.88f, 1.00f},  // kDeepWater
        {0.06f, 0.22f, 0.72f, 1.00f},  // kRoughWater
        {0.95f, 0.72f, 0.14f, 1.00f},  // kLedge
        {0.68f, 0.16f, 0.86f, 1.00f},  // kPit
        {0.96f, 0.88f, 0.24f, 1.00f},  // kInteractive
        {0.88f, 0.22f, 0.22f, 1.00f},  // kSolid
        {0.55f, 0.55f, 0.55f, 0.50f},  // kUnknown
    }};

std::optional<OverworldCollisionCategory> ParseCategoryKey(
    std::string_view key) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(key));
  for (size_t i = 0; i < kCategoryKeys.size(); ++i) {
    if (lower == kCategoryKeys[i]) {
      return static_cast<OverworldCollisionCategory>(i);
    }
  }
  return std::nullopt;
}

std::optional<uint8_t> ParseHexByteKey(std::string_view text) {
  std::string s(absl::StripAsciiWhitespace(text));
  if (s.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s = s.substr(2);
  } else if (s[0] == '$') {
    base = 16;
    s = s.substr(1);
  }
  if (s.empty()) {
    return std::nullopt;
  }
  try {
    size_t used = 0;
    const long long val = std::stoll(s, &used, base);
    if (used != s.size() || val < 0 || val > 0xFF) {
      return std::nullopt;
    }
    return static_cast<uint8_t>(val);
  } catch (...) {
    return std::nullopt;
  }
}

absl::Status AtomicWriteRuleFile(const std::filesystem::path& path,
                                 std::string_view contents) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Could not create directory '%s': %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  static std::atomic<uint64_t> seq{0};
  const auto tmp = path.parent_path() / (path.filename().string() +
                                         ".yaze-tmp." + std::to_string(seq++));
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::InternalError(
          absl::StrFormat("Could not open temp file '%s'", tmp.string()));
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return absl::InternalError(
          absl::StrFormat("Failed writing '%s'", tmp.string()));
    }
  }
#if defined(_WIN32)
  if (!MoveFileExW(tmp.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(
        absl::StrFormat("Failed to replace '%s'", path.string()));
  }
#else
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(absl::StrFormat("Failed to replace '%s': %s",
                                               path.string(), ec.message()));
  }
#endif
  return absl::OkStatus();
}

bool ResolveTileTypesForMap(const Overworld& overworld, int map_id,
                            std::array<uint8_t, kNumTileTypes>* out,
                            bool crenel_vine) {
  if (auto resolved = overworld.GetTile8CollisionTypes(map_id); resolved.ok()) {
    *out = *resolved;
    const auto* page = overworld.overworld_map(map_id);
    if (crenel_vine && page) {
      for (auto id : {0x09a, 0x16a}) {
        if (IsCrenelVine(page->parent(), id, true))
          (*out)[id] = 0x65;
      }
    }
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
  const auto& base = overworld.tiles16_for_map_base(map_id);
  if (tile16_id < base.size()) {
    *out = base[tile16_id];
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

bool EvaluateCell(const Overworld& overworld, const OverworldBlockset& blockset,
                  int map_id, int local_tx, int local_ty,
                  const std::array<uint8_t, kNumTileTypes>& tile_types,
                  const std::set<uint16_t>& record413_ids,
                  const OverworldCollisionRuleSet& rules,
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
  out->tile8_ids = qids;
  out->resolved = true;
  for (size_t q = 0; q < 4; ++q) {
    const uint8_t tt = tile_types[qids[q] & 0x1FFu];
    out->quad_tile_types[q] = tt;
    out->quad_categories[q] = rules.Classify(tt);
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

bool SeamIsMismatch(OverworldCollisionCategory lcat,
                    OverworldCollisionCategory ncat,
                    const OverworldCollisionRuleSet& rules) {
  const bool l_foot = (lcat == OverworldCollisionCategory::kWalkable ||
                       lcat == OverworldCollisionCategory::kStairs);
  const bool n_foot = (ncat == OverworldCollisionCategory::kWalkable ||
                       ncat == OverworldCollisionCategory::kStairs);
  const bool l_block = IsHardBlockedCategory(lcat);
  const bool n_block = IsHardBlockedCategory(ncat);
  if (rules.flag_walkable_vs_solid &&
      ((l_foot && n_block) || (l_block && n_foot))) {
    return true;
  }
  if (rules.flag_water_vs_solid && ((IsWaterCategory(lcat) && n_block) ||
                                    (l_block && IsWaterCategory(ncat)))) {
    return true;
  }
  if (rules.flag_ledge_mismatches &&
      ((lcat == OverworldCollisionCategory::kLedge && n_block) ||
       (l_block && ncat == OverworldCollisionCategory::kLedge))) {
    return true;
  }
  return false;
}

}  // namespace

OverworldCollisionRuleSet OverworldCollisionRuleSet::Default() {
  OverworldCollisionRuleSet rules;
  rules.ResetDefaults();
  return rules;
}

void OverworldCollisionRuleSet::ResetDefaults() {
  for (int tt = 0; tt < 256; ++tt) {
    tile_type_table[static_cast<size_t>(tt)] =
        ClassifyOverworldTileType(static_cast<uint8_t>(tt));
  }
  category_colors = kDefaultCategoryColors;
  flag_walkable_vs_solid = true;
  flag_water_vs_solid = false;
  flag_ledge_mismatches = false;
}

int OverworldCollisionRuleSet::CustomOverrideCount() const {
  int count = 0;
  for (int tt = 0; tt < 256; ++tt) {
    if (tile_type_table[static_cast<size_t>(tt)] !=
        ClassifyOverworldTileType(static_cast<uint8_t>(tt))) {
      ++count;
    }
  }
  return count;
}

absl::StatusOr<OverworldCollisionRuleSet> OverworldCollisionRuleSet::Parse(
    std::string_view json_text) {
  OrderedJson root;
  try {
    root = OrderedJson::parse(json_text.begin(), json_text.end());
  } catch (const OrderedJson::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid collision rules JSON: %s", e.what()));
  }
  if (!root.is_object()) {
    return absl::InvalidArgumentError("Collision rules root must be an object");
  }
  if (root.contains("schema") &&
      (!root["schema"].is_string() ||
       root["schema"].get<std::string>() != kCollisionRulesSchema)) {
    return absl::InvalidArgumentError(
        "Unsupported collision rules schema (expected "
        "yaze.overworld_collision_rules.v1)");
  }

  OverworldCollisionRuleSet rules = OverworldCollisionRuleSet::Default();

  if (root.contains("seam_rules") && root["seam_rules"].is_object()) {
    const auto& sr = root["seam_rules"];
    if (sr.contains("flag_walkable_vs_solid") &&
        sr["flag_walkable_vs_solid"].is_boolean()) {
      rules.flag_walkable_vs_solid = sr["flag_walkable_vs_solid"].get<bool>();
    }
    if (sr.contains("flag_water_vs_solid") &&
        sr["flag_water_vs_solid"].is_boolean()) {
      rules.flag_water_vs_solid = sr["flag_water_vs_solid"].get<bool>();
    }
    if (sr.contains("flag_ledge_mismatches") &&
        sr["flag_ledge_mismatches"].is_boolean()) {
      rules.flag_ledge_mismatches = sr["flag_ledge_mismatches"].get<bool>();
    }
  }

  if (root.contains("tile_type_overrides") &&
      root["tile_type_overrides"].is_object()) {
    for (const auto& [k, v] : root["tile_type_overrides"].items()) {
      auto tt = ParseHexByteKey(k);
      if (!tt.has_value() || !v.is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Invalid tile_type_overrides entry '%s'", k));
      }
      auto cat = ParseCategoryKey(v.get<std::string>());
      if (!cat.has_value()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Unknown collision category '%s'", v.get<std::string>()));
      }
      rules.SetTileTypeCategory(*tt, *cat);
    }
  }

  if (root.contains("category_colors") && root["category_colors"].is_object()) {
    for (const auto& [k, v] : root["category_colors"].items()) {
      auto cat = ParseCategoryKey(k);
      if (!cat.has_value() || !v.is_array() || v.size() != 4) {
        continue;
      }
      std::array<float, 4> rgba{};
      bool ok = true;
      for (size_t i = 0; i < 4; ++i) {
        if (!v[i].is_number()) {
          ok = false;
          break;
        }
        rgba[i] = std::clamp(v[i].get<float>(), 0.0f, 1.0f);
      }
      if (ok) {
        rules.category_colors[static_cast<size_t>(*cat)] = rgba;
      }
    }
  }

  return rules;
}

absl::StatusOr<OverworldCollisionRuleSet>
OverworldCollisionRuleSet::LoadFromFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Collision rules file not found: %s", path.string()));
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  return Parse(bytes);
}

std::string OverworldCollisionRuleSet::Serialize() const {
  OrderedJson root;
  root["schema"] = kCollisionRulesSchema;
  root["seam_rules"] = OrderedJson{
      {"flag_walkable_vs_solid", flag_walkable_vs_solid},
      {"flag_water_vs_solid", flag_water_vs_solid},
      {"flag_ledge_mismatches", flag_ledge_mismatches},
  };

  OrderedJson overrides = OrderedJson::object();
  for (int tt = 0; tt < 256; ++tt) {
    const auto cat = tile_type_table[static_cast<size_t>(tt)];
    if (cat != ClassifyOverworldTileType(static_cast<uint8_t>(tt))) {
      overrides[absl::StrFormat("0x%02X", tt)] =
          kCategoryKeys[static_cast<size_t>(cat)];
    }
  }
  root["tile_type_overrides"] = std::move(overrides);

  OrderedJson colors = OrderedJson::object();
  for (size_t i = 0; i < kOverworldCollisionCategoryCount; ++i) {
    colors[kCategoryKeys[i]] = OrderedJson::array({
        category_colors[i][0],
        category_colors[i][1],
        category_colors[i][2],
        category_colors[i][3],
    });
  }
  root["category_colors"] = std::move(colors);
  return root.dump(2) + "\n";
}

absl::Status OverworldCollisionRuleSet::SaveToFile(
    const std::filesystem::path& path) const {
  if (path.empty()) {
    return absl::InvalidArgumentError("Collision rules save path is empty");
  }
  return AtomicWriteRuleFile(path, Serialize());
}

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
  return AuditOverworldMapCollision(overworld, rom, map_id,
                                    OverworldCollisionRuleSet::Default());
}

OverworldMapCollisionAudit AuditOverworldMapCollision(
    const Overworld& overworld, const Rom* rom, int map_id,
    const OverworldCollisionRuleSet& rules, bool crenel_vine) {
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
  if (!ResolveTileTypesForMap(overworld, map_id, &tile_types, crenel_vine)) {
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
                        record413_ids, rules, &cell)) {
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
    if (overworld.is_loaded() &&
        overworld.overworld_map(neighbor_id) == nullptr) {
      continue;
    }

    std::array<uint8_t, kNumTileTypes> neighbor_tt{};
    if (!ResolveTileTypesForMap(overworld, neighbor_id, &neighbor_tt,
                                crenel_vine)) {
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
          lq1 = 1;
          nq0 = 2;
          nq1 = 3;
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
          lq1 = 2;
          nq0 = 1;
          nq1 = 3;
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
                        neighbor_r413, rules, &ncell)) {
        continue;
      }

      const auto lcat = DominantEdgeCategory(lcell.quad_categories[lq0],
                                             lcell.quad_categories[lq1]);
      const auto ncat = DominantEdgeCategory(ncell.quad_categories[nq0],
                                             ncell.quad_categories[nq1]);

      if (SeamIsMismatch(lcat, ncat, rules)) {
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
