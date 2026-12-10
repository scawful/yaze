#include "zelda3/gfx_sheet_consumers.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "absl/strings/str_format.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {
namespace {

void Add(GfxSheetConsumerReport* report, std::string kind, std::string id,
         std::string label, int context_id = -1) {
  GfxSheetConsumer row;
  row.kind = std::move(kind);
  row.id = std::move(id);
  row.label = std::move(label);
  row.context_id = context_id;
  report->consumers.push_back(std::move(row));
}

const Tile16UsageEntry* FindTile16Entry(const TileAbstractionCatalog& catalog,
                                        uint16_t tile16_id, bool page_local) {
  for (const auto& entry : catalog.tile16_entries) {
    if (entry.tile_id != tile16_id) {
      continue;
    }
    if (page_local != entry.page_map_id.has_value()) {
      continue;
    }
    return &entry;
  }
  return nullptr;
}

}  // namespace

bool IsLiftableDungeonObject(int object_id) {
  return object_id == 0xFAF || object_id == 0x095 || object_id == 0x0BC;
}

std::vector<GfxSheetObjectHit> CollectRoomObjectHitsForSheet(
    Rom* rom, const GfxSheetInventory& inventory, uint16_t sheet_id,
    int max_rooms) {
  std::vector<GfxSheetObjectHit> hits;
  if (rom == nullptr || !rom->is_loaded() ||
      sheet_id >= inventory.sheets.size() || max_rooms <= 0) {
    return hits;
  }
  const auto& entry = inventory.sheets[sheet_id];
  if (entry.usage.room_blocksets.empty()) {
    return hits;
  }

  std::vector<int> room_ids;
  for (const auto& [room_id, info] : inventory.rooms) {
    if (std::find(entry.usage.room_blocksets.begin(),
                  entry.usage.room_blocksets.end(),
                  static_cast<int>(info.blockset)) ==
        entry.usage.room_blocksets.end()) {
      continue;
    }
    room_ids.push_back(room_id);
  }
  std::sort(room_ids.begin(), room_ids.end());
  if (static_cast<int>(room_ids.size()) > max_rooms) {
    room_ids.resize(static_cast<size_t>(max_rooms));
  }

  for (int room_id : room_ids) {
    Room room = LoadRoomFromRom(rom, room_id);
    std::set<int> seen;
    for (const auto& object : room.GetTileObjects()) {
      const int object_id = static_cast<int>(object.id_) & 0xFFFF;
      if (!seen.insert(object_id).second) {
        continue;
      }
      GfxSheetObjectHit hit;
      hit.room_id = room_id;
      hit.object_id = object_id;
      if (object_id == 0xFAF) {
        hit.role = "liftable-pot";
      } else if (object_id == 0x095 || object_id == 0x0BC) {
        hit.role = "pot-trim";
      }
      hits.push_back(std::move(hit));
    }
  }
  return hits;
}

absl::StatusOr<GfxSheetConsumerReport> BuildGfxSheetConsumerReport(
    const GfxSheetInventory& inventory, uint16_t sheet_id,
    const TileAbstractionCatalog* tile16_catalog,
    const std::vector<GfxSheetObjectHit>& object_hits) {
  if (sheet_id >= inventory.sheets.size()) {
    return absl::OutOfRangeError(
        absl::StrFormat("Sheet 0x%02X is outside the inventory", sheet_id));
  }
  const auto& entry = inventory.sheets[sheet_id];
  GfxSheetConsumerReport report;
  report.sheet_id = sheet_id;
  report.found = true;
  report.engine_loaded = entry.engine_loaded;
  report.reserved = entry.reserved;
  report.free_16x16_blocks = static_cast<int>(entry.FreeBlocks().size());

  std::set<std::string> domains;
  if (entry.engine_loaded || entry.reserved) {
    domains.insert("ui_engine");
    Add(&report, "ui_engine", absl::StrFormat("0x%02X", sheet_id),
        entry.engine_loaded ? "Engine-loaded sheet" : "Reserved sheet");
  }
  if (!entry.usage.ow_areas_static.empty() ||
      !entry.usage.ow_areas_sprite.empty()) {
    domains.insert("overworld");
  }
  if (!entry.usage.room_blocksets.empty() ||
      !entry.usage.rooms_sprite.empty() ||
      !entry.usage.main_blocksets.empty()) {
    domains.insert("dungeon");
  }
  if (!entry.usage.spritesets.empty() || !entry.usage.ow_areas_sprite.empty() ||
      !entry.usage.rooms_sprite.empty()) {
    domains.insert("sprite");
  }
  report.shared_sheet_domains = static_cast<int>(domains.size());

  for (int area : entry.usage.ow_areas_static) {
    uint16_t overlay = 0x00FF;
    if (auto it = inventory.overworld_areas.find(area);
        it != inventory.overworld_areas.end()) {
      overlay = it->second.subscreen_overlay;
    }
    Add(&report, "overworld_area", absl::StrFormat("0x%02X", area),
        "Overworld static graphics", area);
    if (overlay != 0x00FF && overlay != 0) {
      Add(&report, "overworld_subscreen", absl::StrFormat("0x%04X", overlay),
          absl::StrFormat("Subscreen on map 0x%02X", area), area);
    }
  }
  for (int area : entry.usage.ow_areas_sprite) {
    Add(&report, "sprite", absl::StrFormat("ow-sprite:0x%02X", area),
        "Overworld sprite graphics", area);
  }
  for (int spriteset : entry.usage.spritesets) {
    Add(&report, "sprite", absl::StrFormat("spriteset:%d", spriteset),
        "Spriteset", spriteset);
  }
  for (int room : entry.usage.rooms_sprite) {
    Add(&report, "sprite", absl::StrFormat("room-sprite:0x%03X", room),
        "Room spriteset", room);
  }

  const bool have_object_hits = !object_hits.empty();
  std::set<int> dungeon_rooms;
  for (const auto& [room_id, info] : inventory.rooms) {
    const bool blockset = std::find(entry.usage.room_blocksets.begin(),
                                    entry.usage.room_blocksets.end(),
                                    static_cast<int>(info.blockset)) !=
                          entry.usage.room_blocksets.end();
    if (blockset) {
      dungeon_rooms.insert(room_id);
    }
  }
  if (!have_object_hits) {
    for (int room : dungeon_rooms) {
      Add(&report, "dungeon_object", absl::StrFormat("room:0x%03X", room),
          "Room blockset (object tileset)", room);
    }
    for (int blockset : entry.usage.room_blocksets) {
      if (dungeon_rooms.empty()) {
        Add(&report, "dungeon_object", absl::StrFormat("roomset:%d", blockset),
            "Room blockset index", blockset);
      }
    }
  }

  if (tile16_catalog != nullptr) {
    std::set<std::pair<uint16_t, std::string>> overlay_seen;
    for (const auto& use : Tile16sForSheet(*tile16_catalog, sheet_id)) {
      GfxSheetConsumer row;
      row.kind = "overworld_tile16";
      row.has_tile16 = true;
      row.tile16_id = use.tile16_id;
      row.page_local = use.page_local;
      row.id = absl::StrFormat("0x%03X", use.tile16_id);
      row.context_id = use.maps.empty() ? -1 : use.maps.front();
      row.label = use.page_local ? "Page-local Tile16" : "Global Tile16";
      if (!use.maps.empty()) {
        row.label += absl::StrFormat(" on %zu map(s)", use.maps.size());
      }
      report.consumers.push_back(std::move(row));

      if (const auto* entry16 =
              FindTile16Entry(*tile16_catalog, use.tile16_id, use.page_local);
          entry16 != nullptr) {
        for (const auto& user : entry16->overlay_users) {
          if (!overlay_seen.insert({use.tile16_id, user}).second) {
            continue;
          }
          GfxSheetConsumer overlay;
          overlay.kind = "overworld_overlay";
          overlay.has_tile16 = true;
          overlay.tile16_id = use.tile16_id;
          overlay.id = user;
          overlay.label = absl::StrFormat("Overlay stream uses Tile16 0x%03X",
                                          use.tile16_id);
          overlay.context_id = use.maps.empty() ? -1 : use.maps.front();
          report.consumers.push_back(std::move(overlay));
        }
      }
    }
  }

  std::set<std::pair<int, int>> object_seen;
  for (const auto& hit : object_hits) {
    if (!object_seen.insert({hit.room_id, hit.object_id}).second) {
      continue;
    }
    const bool liftable =
        IsLiftableDungeonObject(hit.object_id) || !hit.role.empty();
    GfxSheetConsumer row;
    row.kind = liftable ? "dungeon_liftable" : "dungeon_object";
    row.context_id = hit.room_id;
    row.id = absl::StrFormat("obj:0x%03X", hit.object_id);
    if (liftable) {
      row.label = hit.role.empty() ? "Liftable object" : hit.role;
    } else {
      row.label = absl::StrFormat("Room 0x%03X object", hit.room_id);
    }
    report.consumers.push_back(std::move(row));
  }
  return report;
}

}  // namespace yaze::zelda3
