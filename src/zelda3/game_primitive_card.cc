#include "zelda3/game_primitive_card.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {
namespace {

constexpr uint8_t kTileTypePortal64 = 0x64;
constexpr uint8_t kTileTypeMinish65 = 0x65;

void AddStop(std::vector<std::string>* stops, std::string stop) {
  if (std::find(stops->begin(), stops->end(), stop) == stops->end()) {
    stops->push_back(std::move(stop));
  }
}

void AttachExamples(GamePrimitiveCard* card,
                    const std::vector<GamePrimitiveExample>* index) {
  if (index == nullptr) {
    return;
  }
  for (const auto& ex : *index) {
    if (ex.kind == card->kind &&
        (ex.id.empty() || absl::EqualsIgnoreCase(ex.id, card->id))) {
      card->examples.push_back(ex);
    }
  }
}

const Tile16InventoryEntry* FindInventoryEntry(
    const Tile16InventoryReport* report, uint16_t tile_id) {
  if (report == nullptr) {
    return nullptr;
  }
  for (const auto& entry : report->entries) {
    if (entry.tile_id == tile_id) {
      return &entry;
    }
  }
  return nullptr;
}

bool SpecialSharedBankInactive(const GamePrimitiveCardOptions& options) {
  if (options.tile16_report == nullptr ||
      !options.tile16_report->oost_present ||
      options.tile16_report->oost_world2_active) {
    return false;
  }
  int world = options.tile16_report->target_world;
  if (options.map_id.has_value()) {
    world = WorldForOverworldMap(*options.map_id);
  }
  return world == 2;
}

bool SheetHasSharedOwDungeon(const GfxSheetInventoryEntry& entry) {
  const bool dungeon = !entry.usage.room_blocksets.empty() ||
                       !entry.usage.main_blocksets.empty();
  const bool overworld = !entry.usage.ow_areas_static.empty();
  return dungeon && overworld;
}

std::vector<int> RoomBlocksetSheets(const GfxSheetInventory& inventory,
                                    int room_id) {
  std::vector<int> sheets;
  auto it = inventory.rooms.find(room_id);
  if (it == inventory.rooms.end()) {
    return sheets;
  }
  const int blockset = it->second.blockset;
  if (blockset < 0 ||
      blockset >= static_cast<int>(inventory.room_blocksets.size())) {
    return sheets;
  }
  std::set<int> unique;
  for (uint8_t sheet : inventory.room_blocksets[blockset]) {
    unique.insert(sheet);
  }
  sheets.assign(unique.begin(), unique.end());
  return sheets;
}

void SummarizeConsumers(GamePrimitiveCard* card, bool full_consumers) {
  card->consumer_count = static_cast<int>(card->consumers.size());
  card->consumer_counts.clear();
  for (const auto& row : card->consumers) {
    card->consumer_counts[row.kind] += 1;
  }
  constexpr int kSampleLimit = 24;
  if (full_consumers || card->consumer_count <= kSampleLimit) {
    card->consumers_truncated = false;
    return;
  }
  std::vector<GfxSheetConsumer> sample;
  std::set<std::string> seen_kind;
  std::set<int> used;
  for (int i = 0; i < card->consumer_count; ++i) {
    if (seen_kind.insert(card->consumers[i].kind).second) {
      sample.push_back(card->consumers[i]);
      used.insert(i);
      if (static_cast<int>(sample.size()) >= kSampleLimit) {
        break;
      }
    }
  }
  for (int i = 0; i < card->consumer_count &&
                  static_cast<int>(sample.size()) < kSampleLimit;
       ++i) {
    if (used.insert(i).second) {
      sample.push_back(card->consumers[i]);
    }
  }
  card->consumers = std::move(sample);
  card->consumers_truncated = true;
}

GamePrimitiveCollisionInfo CollisionFromTileTypes(
    const std::array<uint8_t, 4>& types) {
  GamePrimitiveCollisionInfo info;
  info.present = true;
  info.tile_types = types;
  int standable_votes = 0;
  for (int i = 0; i < 4; ++i) {
    const auto cat = ClassifyOverworldTileType(types[i]);
    info.categories[i] = OverworldCollisionCategoryName(cat);
    if (cat == OverworldCollisionCategory::kWalkable ||
        cat == OverworldCollisionCategory::kStairs) {
      ++standable_votes;
    }
  }
  info.standable = standable_votes >= 2;
  return info;
}

absl::StatusOr<GamePrimitiveCard> BuildTile16Card(
    const GamePrimitiveCardOptions& options) {
  const uint16_t tile_id = static_cast<uint16_t>(options.id & 0xFFFF);
  GamePrimitiveCard card;
  card.kind = "tile16";
  card.id = absl::StrFormat("0x%03X", tile_id);
  card.label = absl::StrFormat("Tile16 0x%03X", tile_id);
  card.sources.push_back("tile16_inventory");

  std::array<uint8_t, 4> types{0, 0, 0, 0};
  if (const auto* entry = FindInventoryEntry(options.tile16_report, tile_id);
      entry != nullptr) {
    types = entry->tile_types;
    card.label = entry->label.empty() ? card.label : entry->label;
    if (entry->hazard_portal_64) {
      AddStop(&card.hard_stops, "tile_type_64");
    }
    if (entry->hazard_minish_65) {
      AddStop(&card.hard_stops, "tile_type_65");
    }
    if (entry->asm_pinned) {
      AddStop(&card.hard_stops, "pin_asm");
    }
    for (const auto& src : entry->pin_sources) {
      if (absl::StrContains(absl::AsciiStrToLower(src), "ov")) {
        AddStop(&card.hard_stops, "pin_overlay");
      }
    }
    if (entry->has_terrain) {
      card.sources.push_back("terrain_catalog");
      card.terrain_category = entry->terrain.category;
      card.terrain_review_state = entry->terrain.review_state;
    }
    card.material_tags = entry->material_tags;
    GfxSheetConsumer row;
    row.kind = "overworld_tile16";
    row.id = card.id;
    row.label = card.label;
    row.has_tile16 = true;
    row.tile16_id = tile_id;
    if (!entry->top_maps.empty()) {
      row.context_id = entry->top_maps.front().first;
    }
    card.consumers.push_back(std::move(row));
  } else if (options.overworld != nullptr) {
    const int world =
        options.map_id.has_value() ? WorldForOverworldMap(*options.map_id) : 0;
    const int bank =
        options.overworld->HasDedicatedWorldTile16(world) ? world : 0;
    const auto& defs = options.overworld->tiles16_for_world(bank);
    const auto& all_types = options.overworld->all_tiles_types();
    if (tile_id < defs.size()) {
      for (int q = 0; q < 4; ++q) {
        const uint16_t chr = Tile16QuadrantInfo(defs[tile_id], q).id_;
        types[q] = chr < all_types.size() ? all_types[chr] : 0;
      }
      card.sources.push_back("overworld_defs");
    }
  }
  for (uint8_t t : types) {
    if (t == kTileTypePortal64) {
      AddStop(&card.hard_stops, "tile_type_64");
    }
    if (t == kTileTypeMinish65) {
      AddStop(&card.hard_stops, "tile_type_65");
    }
  }
  card.collision = CollisionFromTileTypes(types);
  card.interaction = card.collision;

  if (SpecialSharedBankInactive(options)) {
    AddStop(&card.hard_stops, "world2_inactive");
  }
  if (options.overlay_users != nullptr) {
    if (auto it = options.overlay_users->find(tile_id);
        it != options.overlay_users->end()) {
      card.sources.push_back("overlay_streams");
      for (const auto& user : it->second) {
        GfxSheetConsumer row;
        row.kind = "overworld_overlay";
        row.id = user;
        row.label = absl::StrFormat("Overlay stream uses Tile16 %s", card.id);
        row.has_tile16 = true;
        row.tile16_id = tile_id;
        card.consumers.push_back(std::move(row));
      }
      AddStop(&card.hard_stops, "pin_overlay");
    }
  }
  if (options.abyss_catalog != nullptr) {
    if (const auto* cat = options.abyss_catalog->Find(tile_id);
        cat != nullptr && cat->pinned) {
      AddStop(&card.hard_stops, "pin_catalog");
    }
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildSheetCard(
    const GamePrimitiveCardOptions& options) {
  if (options.inventory == nullptr) {
    return absl::InvalidArgumentError("sheet card requires inventory");
  }
  const uint16_t sheet_id = static_cast<uint16_t>(options.id & 0xFFFF);
  std::vector<GfxSheetObjectHit> hits;
  if (options.include_room_objects && options.rom != nullptr) {
    hits = CollectRoomObjectHitsForSheet(options.rom, *options.inventory,
                                         sheet_id);
  }
  ASSIGN_OR_RETURN(
      auto report,
      BuildGfxSheetConsumerReport(
          *options.inventory, sheet_id,
          options.include_tile16_on_sheet ? options.tile16_catalog : nullptr,
          hits));
  GamePrimitiveCard card;
  card.kind = "sheet";
  card.id = absl::StrFormat("0x%02X", sheet_id);
  card.label = absl::StrFormat("Graphics sheet 0x%02X", sheet_id);
  card.sources.push_back("gfx_sheet_consumers");
  card.consumers = std::move(report.consumers);
  card.collision.present = true;
  card.collision.free_16x16_blocks = report.free_16x16_blocks;
  if (report.shared_sheet_domains > 1) {
    AddStop(&card.hard_stops, "shared_sheet_domains");
  }
  if (report.engine_loaded) {
    AddStop(&card.hard_stops, "engine_loaded");
  }
  if (report.reserved) {
    AddStop(&card.hard_stops, "reserved_sheet");
  }
  if (options.rom != nullptr && UsesJapaneseGfxSheetTables(*options.rom)) {
    AddStop(&card.hard_stops, "japanese_gfx_tables");
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildChrCard(
    const GamePrimitiveCardOptions& options) {
  if (options.tile16_catalog == nullptr) {
    return absl::InvalidArgumentError("chr card requires tile16 catalog");
  }
  const int sheet_id = static_cast<int>(options.id & 0xFF);
  int local_chr = options.local_chr;
  if (local_chr < 0) {
    local_chr = static_cast<int>((options.id >> 8) & 0x3F);
  }
  if (local_chr < 0 || local_chr > 63) {
    return absl::InvalidArgumentError("--chr must be 0..63 for kind=chr");
  }
  GamePrimitiveCard card;
  card.kind = "chr";
  card.id = absl::StrFormat("0x%02X:%d", sheet_id, local_chr);
  card.label =
      absl::StrFormat("Sheet 0x%02X local CHR %d", sheet_id, local_chr);
  card.sources.push_back("tile_abstraction_sheet_chr");

  for (const auto& chr : options.tile16_catalog->sheet_chrs) {
    if (chr.sheet_id != sheet_id || chr.local_chr != local_chr) {
      continue;
    }
    card.collision.present = true;
    card.collision.vram_slots.assign(chr.vram_slots.begin(),
                                     chr.vram_slots.end());
    card.collision.high_palette_half = chr.high_palette_half;
    for (uint16_t tid : chr.global_tile16_ids) {
      GfxSheetConsumer row;
      row.kind = "overworld_tile16";
      row.id = absl::StrFormat("0x%03X", tid);
      row.label = "Global Tile16 using this CHR";
      row.has_tile16 = true;
      row.tile16_id = tid;
      if (!chr.screens.empty()) {
        row.context_id = chr.screens.front();
      }
      card.consumers.push_back(std::move(row));
    }
  }
  if (options.inventory != nullptr) {
    if (auto sheet_card = BuildSheetCard(options); sheet_card.ok()) {
      for (const auto& stop : sheet_card->hard_stops) {
        AddStop(&card.hard_stops, stop);
      }
      card.sources.push_back("gfx_sheet_consumers");
    }
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildObjectCard(
    const GamePrimitiveCardOptions& options) {
  const int object_id = static_cast<int>(options.id & 0xFFFF);
  GamePrimitiveCard card;
  card.kind = "object";
  card.id = absl::StrFormat("0x%03X", object_id);
  card.label = absl::StrFormat("Dungeon object 0x%03X", object_id);
  card.sources.push_back("object_parser");
  card.interaction.present = true;
  card.interaction.liftable = IsLiftableDungeonObject(object_id);
  if (object_id == 0xFAF) {
    card.interaction.role = "liftable-pot";
  } else if (object_id == 0x095 || object_id == 0x0BC) {
    card.interaction.role = "pot-trim";
  }
  card.collision = card.interaction;

  if (options.rom != nullptr && options.rom->is_loaded()) {
    ObjectParser parser(options.rom);
    const auto draw = parser.GetObjectDrawInfo(static_cast<int16_t>(object_id));
    card.collision.draw_routine_id = draw.draw_routine_id;
    card.collision.draw_routine_name = draw.routine_name;
    card.interaction.draw_routine_id = draw.draw_routine_id;
    card.interaction.draw_routine_name = draw.routine_name;
    if (auto tiles = parser.ParseObject(static_cast<int16_t>(object_id));
        tiles.ok()) {
      std::set<int> sheets;
      for (const auto& tile : *tiles) {
        // TileInfo id_ is VRAM tile index; sheet resolution needs room context.
        (void)tile;
      }
      GfxSheetConsumer row;
      row.kind =
          card.interaction.liftable ? "dungeon_liftable" : "dungeon_object";
      row.id = card.id;
      row.label =
          card.interaction.role.empty() ? card.label : card.interaction.role;
      row.context_id = options.room_id.value_or(-1);
      card.consumers.push_back(std::move(row));
    }
  } else {
    GfxSheetConsumer row;
    row.kind =
        card.interaction.liftable ? "dungeon_liftable" : "dungeon_object";
    row.id = card.id;
    row.label = card.label;
    card.consumers.push_back(std::move(row));
  }

  if (options.inventory != nullptr) {
    if (!options.room_id.has_value()) {
      AddStop(&card.hard_stops, "sheet_risk_unknown");
    } else {
      card.sheet_ids = RoomBlocksetSheets(*options.inventory, *options.room_id);
      if (card.sheet_ids.empty()) {
        AddStop(&card.hard_stops, "sheet_risk_unknown");
      } else {
        card.sources.push_back("gfx_sheet_inventory");
        for (int sheet_id : card.sheet_ids) {
          if (sheet_id < 0 ||
              sheet_id >= static_cast<int>(options.inventory->sheets.size())) {
            continue;
          }
          const auto& entry = options.inventory->sheets[sheet_id];
          GfxSheetConsumer row;
          row.kind = "dungeon_sheet";
          row.id = absl::StrFormat("0x%02X", sheet_id);
          row.label = "Room blockset sheet";
          row.context_id = *options.room_id;
          card.consumers.push_back(std::move(row));
          if (SheetHasSharedOwDungeon(entry)) {
            AddStop(&card.hard_stops, "shared_sheet_domains");
          }
          if (entry.engine_loaded) {
            AddStop(&card.hard_stops, "engine_loaded");
          }
          if (entry.reserved) {
            AddStop(&card.hard_stops, "reserved_sheet");
          }
        }
      }
    }
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildSpriteCard(
    const GamePrimitiveCardOptions& options) {
  if (options.inventory == nullptr) {
    return absl::InvalidArgumentError("sprite card requires inventory");
  }
  const uint16_t sheet_id = static_cast<uint16_t>(options.id & 0xFFFF);
  if (sheet_id >= options.inventory->sheets.size()) {
    return absl::OutOfRangeError("sheet out of range");
  }
  const auto& entry = options.inventory->sheets[sheet_id];
  GamePrimitiveCard card;
  card.kind = "sprite";
  card.id = absl::StrFormat("0x%02X", sheet_id);
  card.label = absl::StrFormat("Sprite sheet 0x%02X", sheet_id);
  card.sources.push_back("gfx_sheet_inventory");
  for (int set : entry.usage.spritesets) {
    GfxSheetConsumer row;
    row.kind = "sprite";
    row.id = absl::StrFormat("spriteset:%d", set);
    row.label = "Spriteset";
    row.context_id = set;
    card.consumers.push_back(std::move(row));
  }
  for (int area : entry.usage.ow_areas_sprite) {
    GfxSheetConsumer row;
    row.kind = "sprite";
    row.id = absl::StrFormat("ow-sprite:0x%02X", area);
    row.label = "Overworld sprite graphics";
    row.context_id = area;
    card.consumers.push_back(std::move(row));
  }
  for (int room : entry.usage.rooms_sprite) {
    GfxSheetConsumer row;
    row.kind = "sprite";
    row.id = absl::StrFormat("room-sprite:0x%03X", room);
    row.label = "Room spriteset";
    row.context_id = room;
    card.consumers.push_back(std::move(row));
  }
  for (const auto& label : entry.labels) {
    card.interaction.present = true;
    card.interaction.role = label;
    break;
  }
  if (entry.reserved || entry.engine_loaded) {
    AddStop(&card.hard_stops,
            entry.engine_loaded ? "engine_loaded" : "reserved_sheet");
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildPaletteCard(
    const GamePrimitiveCardOptions& options) {
  GamePrimitiveCard card;
  card.kind = "palette";
  card.id = absl::StrFormat("0x%02X", options.id & 0xFF);
  card.label = absl::StrFormat("Palette set 0x%02X", options.id & 0xFF);
  card.sources.push_back("map_profile");
  if (options.map_id.has_value() && options.overworld != nullptr) {
    GfxSheetConsumer row;
    row.kind = "overworld_area";
    row.id = absl::StrFormat("0x%02X", *options.map_id);
    row.label = "Map using this palette context";
    row.context_id = *options.map_id;
    card.consumers.push_back(std::move(row));
  }
  if (options.map_id.has_value() && options.overworld != nullptr) {
    if (const auto* map = options.overworld->overworld_map(*options.map_id);
        map != nullptr) {
      card.area_palette = map->area_palette();
      card.main_palette = map->main_palette();
      card.id = absl::StrFormat("0x%02X", card.area_palette);
      card.label = absl::StrFormat("Area palette 0x%02X (main 0x%02X)",
                                   card.area_palette, card.main_palette);
    }
  }
  AddStop(&card.hard_stops, "verify_profile_fingerprint");
  card.safe_to_edit = false;
  AttachExamples(&card, options.examples_index);
  return card;
}

absl::StatusOr<GamePrimitiveCard> BuildOverlayCard(
    const GamePrimitiveCardOptions& options) {
  GamePrimitiveCard card;
  card.kind = "overlay";
  const uint16_t stream = static_cast<uint16_t>(options.id & 0xFFFF);
  card.id = absl::StrFormat("ov%02X", stream);
  card.label = absl::StrFormat("Overlay stream ov%02X", stream);
  card.sources.push_back("overlay_streams");
  if (options.overlay_users != nullptr) {
    const std::string tag = absl::StrFormat("ov%02X", stream);
    for (const auto& [tile_id, users] : *options.overlay_users) {
      if (users.count(tag) == 0) {
        continue;
      }
      GfxSheetConsumer row;
      row.kind = "overworld_tile16";
      row.id = absl::StrFormat("0x%03X", tile_id);
      row.label = "Tile16 pinned by overlay stream";
      row.has_tile16 = true;
      row.tile16_id = tile_id;
      row.context_id = static_cast<int>(stream);
      card.consumers.push_back(std::move(row));
    }
  }
  if (!card.consumers.empty()) {
    AddStop(&card.hard_stops, "pin_overlay");
  } else {
    AddStop(&card.hard_stops, "overlay_usage_unverified");
  }
  card.safe_to_edit = card.hard_stops.empty();
  AttachExamples(&card, options.examples_index);
  return card;
}

}  // namespace

absl::StatusOr<std::string> NormalizePrimitiveKind(std::string_view kind) {
  std::string k = absl::AsciiStrToLower(std::string(kind));
  if (k == "tile16" || k == "sheet" || k == "chr" || k == "object" ||
      k == "sprite" || k == "palette" || k == "overlay") {
    return k;
  }
  return absl::InvalidArgumentError(
      "kind must be tile16|sheet|chr|object|sprite|palette|overlay");
}

std::vector<std::string> CollectPrimitiveHardStops(
    const GamePrimitiveCardOptions& options, const GamePrimitiveCard& partial) {
  auto stops = partial.hard_stops;
  if (options.rom != nullptr && UsesJapaneseGfxSheetTables(*options.rom)) {
    AddStop(&stops, "japanese_gfx_tables");
  }
  if (partial.kind == "tile16" && SpecialSharedBankInactive(options)) {
    AddStop(&stops, "world2_inactive");
  }
  return stops;
}

absl::StatusOr<std::vector<GamePrimitiveExample>> LoadPrimitiveExamplesFromFile(
    const std::string& path) {
  std::ifstream in(path);
  if (!in) {
    return absl::NotFoundError(absl::StrFormat("Cannot open %s", path));
  }
  nlohmann::json root;
  try {
    in >> root;
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(e.what());
  }
  std::vector<GamePrimitiveExample> out;
  const auto& arr = root.contains("examples") ? root["examples"] : root;
  if (!arr.is_array()) {
    return absl::InvalidArgumentError("examples.json must contain an array");
  }
  for (const auto& item : arr) {
    GamePrimitiveExample ex;
    ex.kind = item.value("kind", "");
    ex.id = item.value("id", "");
    ex.map_or_room = item.value("map_or_room", "");
    ex.rect_or_pos = item.value("rect_or_pos", "");
    ex.artifact_path = item.value("artifact_path", "");
    ex.note = item.value("note", "");
    out.push_back(std::move(ex));
  }
  return out;
}

absl::StatusOr<GamePrimitiveCard> BuildGamePrimitiveCard(
    const GamePrimitiveCardOptions& options) {
  ASSIGN_OR_RETURN(const std::string kind,
                   NormalizePrimitiveKind(options.kind));
  GamePrimitiveCardOptions opts = options;
  opts.kind = kind;
  absl::StatusOr<GamePrimitiveCard> card;
  if (kind == "tile16") {
    card = BuildTile16Card(opts);
  } else if (kind == "sheet") {
    card = BuildSheetCard(opts);
  } else if (kind == "chr") {
    card = BuildChrCard(opts);
  } else if (kind == "object") {
    card = BuildObjectCard(opts);
  } else if (kind == "sprite") {
    card = BuildSpriteCard(opts);
  } else if (kind == "palette") {
    card = BuildPaletteCard(opts);
  } else if (kind == "overlay") {
    card = BuildOverlayCard(opts);
  } else {
    return absl::InvalidArgumentError("unsupported kind");
  }
  if (!card.ok()) {
    return card.status();
  }
  card->hard_stops = CollectPrimitiveHardStops(opts, *card);
  card->safe_to_edit = card->hard_stops.empty();
  SummarizeConsumers(&*card, opts.full_consumers);
  return card;
}

nlohmann::json GamePrimitiveCardToJson(const GamePrimitiveCard& card) {
  nlohmann::json j;
  j["kind"] = card.kind;
  j["id"] = card.id;
  j["label"] = card.label;
  j["safe_to_edit"] = card.safe_to_edit;
  j["hard_stops"] = card.hard_stops;
  j["sources"] = card.sources;
  j["consumers"] = nlohmann::json::array();
  for (const auto& c : card.consumers) {
    nlohmann::json row;
    row["kind"] = c.kind;
    row["id"] = c.id;
    row["label"] = c.label;
    if (c.context_id >= 0) {
      row["context_id"] = c.context_id;
    }
    if (c.has_tile16) {
      row["tile16"] = absl::StrFormat("0x%03X", c.tile16_id);
      row["page_local"] = c.page_local;
    }
    j["consumers"].push_back(std::move(row));
  }
  j["consumer_count"] = card.consumer_count;
  j["consumers_truncated"] = card.consumers_truncated;
  j["consumer_counts"] = card.consumer_counts;
  if (!card.sheet_ids.empty()) {
    j["sheet_ids"] = nlohmann::json::array();
    for (int sheet : card.sheet_ids) {
      j["sheet_ids"].push_back(absl::StrFormat("0x%02X", sheet));
    }
  }
  if (!card.material_tags.empty()) {
    j["material_tags"] = card.material_tags;
  }
  if (!card.terrain_category.empty()) {
    j["terrain_category"] = card.terrain_category;
    j["terrain_review_state"] = card.terrain_review_state;
  }
  if (card.area_palette >= 0) {
    j["area_palette"] = card.area_palette;
    j["main_palette"] = card.main_palette;
  }
  auto collision_json = [&card](const GamePrimitiveCollisionInfo& info) {
    nlohmann::json c = nlohmann::json::object();
    if (!info.present && info.draw_routine_id < 0 && !info.liftable &&
        info.free_16x16_blocks < 0 && info.vram_slots.empty()) {
      return c;
    }
    const bool tile16_collision =
        card.kind == "tile16" &&
        (info.present || info.tile_types != std::array<uint8_t, 4>{});
    if (tile16_collision) {
      c["tile_types"] = nlohmann::json::array();
      c["categories"] = nlohmann::json::array();
      for (int i = 0; i < 4; ++i) {
        c["tile_types"].push_back(
            absl::StrFormat("0x%02X", info.tile_types[i]));
        c["categories"].push_back(info.categories[i]);
      }
      c["standable"] = info.standable;
    }
    if (info.free_16x16_blocks >= 0) {
      c["free_16x16_blocks"] = info.free_16x16_blocks;
    }
    if (!info.vram_slots.empty()) {
      c["vram_slots"] = info.vram_slots;
      c["high_palette_half"] = info.high_palette_half;
    }
    if (info.draw_routine_id >= 0) {
      c["draw_routine_id"] = info.draw_routine_id;
      c["draw_routine_name"] = info.draw_routine_name;
    }
    if (info.liftable || !info.role.empty()) {
      c["liftable"] = info.liftable;
      if (!info.role.empty()) {
        c["role"] = info.role;
      }
    }
    return c;
  };
  j["collision"] = collision_json(card.collision);
  j["interaction"] = collision_json(card.interaction);
  j["examples"] = nlohmann::json::array();
  for (const auto& ex : card.examples) {
    j["examples"].push_back({
        {"map_or_room", ex.map_or_room},
        {"rect_or_pos", ex.rect_or_pos},
        {"artifact_path", ex.artifact_path},
        {"note", ex.note},
    });
  }
  return j;
}

}  // namespace yaze::zelda3
