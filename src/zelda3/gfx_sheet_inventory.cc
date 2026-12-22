#include "zelda3/gfx_sheet_inventory.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <regex>
#include <sstream>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/util/compression.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

constexpr uint32_t kSpritesetTable = 0x5B57;
constexpr int kSpritesetCount = 144;
constexpr uint32_t kRoomBlocksetTable = 0x5D97;
constexpr int kRoomBlocksetCount = 82;
constexpr uint32_t kMainBlocksetPointer = 0x6237;
constexpr int kMainBlocksetCount = 37;
constexpr size_t kTileBytes3bpp = 24;
constexpr size_t kMeasureLimit = 0x8000;

template <size_t N>
bool Contains(const std::array<uint8_t, N>& values, int value) {
  return std::find(values.begin(), values.end(), value) != values.end();
}

// Splits CSV text into rows of fields (RFC 4180 quoting).
std::vector<std::vector<std::string>> ParseCsv(const std::string& text) {
  std::vector<std::vector<std::string>> rows;
  std::vector<std::string> row;
  std::string field;
  bool quoted = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (quoted) {
      if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') {
        field.push_back('"');
        ++i;
      } else if (c == '"') {
        quoted = false;
      } else {
        field.push_back(c);
      }
    } else if (c == '"') {
      quoted = true;
    } else if (c == ',') {
      row.push_back(std::move(field));
      field.clear();
    } else if (c == '\n' || c == '\r') {
      if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
      row.push_back(std::move(field));
      field.clear();
      rows.push_back(std::move(row));
      row.clear();
    } else {
      field.push_back(c);
    }
  }
  if (!field.empty() || !row.empty()) {
    row.push_back(std::move(field));
    rows.push_back(std::move(row));
  }
  return rows;
}

}  // namespace

std::vector<int> GfxSheetInventoryEntry::FreeBlocks() const {
  std::vector<int> free;
  if (reserved || engine_loaded || !has_block_stats) {
    return free;
  }
  for (int block : empty_16x16_blocks) {
    if (std::find(reserved_blocks.begin(), reserved_blocks.end(), block) ==
        reserved_blocks.end()) {
      free.push_back(block);
    }
  }
  return free;
}

absl::StatusOr<GfxSheetInventory> BuildGfxSheetInventory(
    const Rom& rom, const std::map<int, OverworldAreaGfxInfo>& areas,
    const std::map<int, RoomGfxInfo>& rooms,
    const GfxSheetInventoryOptions& options) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  // Display and import callers of the compatibility collector can receive an
  // empty set on failure. Never let that turn native consumers into free space.
  if (areas.empty()) {
    const auto layout = rom.InspectLyraLayout();
    if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
      return absl::FailedPreconditionError(layout.error);
    }
    if (rom::IsNativeSpecialOverworldLayout(layout)) {
      return absl::FailedPreconditionError(
          "Native graphics inventory requires the overworld area bindings");
    }
  }
  ASSIGN_OR_RETURN(const auto window, ResolveGfxSheetWindowLayout(rom));
  if (options.window_world.has_value() && !window.has_value()) {
    return absl::FailedPreconditionError(
        "ROM has no per-world graphics sheet window header at $0F:FED0 "
        "(PC 0x07FED0)");
  }
  const auto& bytes = rom.vector();
  GfxSheetInventory inventory;
  inventory.overworld_areas = areas;
  inventory.rooms = rooms;
  inventory.has_window = window.has_value();
  inventory.window_world = options.window_world;

  // Sheets.
  const size_t total_sheets = ResolveUsableGfxSheetCount(rom);
  inventory.sheets.resize(total_sheets);
  for (uint16_t gfx = 0; gfx < total_sheets; ++gfx) {
    auto& entry = inventory.sheets[gfx];
    entry.gfx = gfx;
    entry.kind = GetGfxSheetStorageKind(gfx);
    if (gfx >= kSpriteSheetBase &&
        gfx - kSpriteSheetBase < kSpriteSheetValueCount) {
      entry.sprite_value = static_cast<uint8_t>(gfx - kSpriteSheetBase);
    }
    entry.reserved = options.reserved_sheets.count(gfx) != 0;
    entry.flagged = options.flagged_sheets.count(gfx) != 0;
    if (auto it = options.reserved_blocks.find(gfx);
        it != options.reserved_blocks.end()) {
      entry.reserved_blocks = it->second;
    }
    entry.engine_loaded = entry.kind != GfxSheetStorageKind::kCompressed3bpp;

    absl::StatusOr<uint32_t> pc;
    if (window.has_value()) {
      const std::optional<GfxSheetWindowWorld> target_world =
          window->ContainsSheet(gfx) ? options.window_world : std::nullopt;
      pc = ReadGfxSheetPcForWorld(rom, gfx, *window, target_world);
    } else {
      pc = ReadGfxSheetPc(rom, gfx, ResolveActiveGfxSheetTables(rom, gfx));
    }
    if (!pc.ok()) {
      entry.error = std::string(pc.status().message());
      continue;
    }
    entry.pc = *pc;

    std::vector<uint8_t> data;
    if (entry.kind == GfxSheetStorageKind::kRaw3bpp) {
      if (entry.pc + kGfxSheet3bppBytes > bytes.size()) {
        entry.error = "raw sheet runs past the ROM end";
        continue;
      }
      data.assign(bytes.begin() + entry.pc,
                  bytes.begin() + entry.pc + kGfxSheet3bppBytes);
      entry.stored_bytes = kGfxSheet3bppBytes;
    } else if (entry.kind == GfxSheetStorageKind::kCompressed3bpp) {
      auto decoded = gfx::lc_lz2::DecompressExact(bytes.data(), bytes.size(),
                                                  entry.pc, kMeasureLimit,
                                                  /*big_endian_copy=*/false);
      if (!decoded.ok()) {
        entry.error = std::string(decoded.status().message());
        continue;
      }
      entry.stored_bytes = decoded->compressed_size;
      data = std::move(decoded->data);
      data.resize(kGfxSheet3bppBytes, 0);
    } else {
      continue;  // 2bpp: engine-loaded, no block statistics.
    }

    entry.has_block_stats = true;
    for (int tile = 0; tile < 64; ++tile) {
      const auto begin = data.begin() + tile * kTileBytes3bpp;
      if (std::all_of(begin, begin + kTileBytes3bpp,
                      [](uint8_t b) { return b == 0; })) {
        ++entry.empty_8x8;
      }
    }
    for (int block = 0; block < kGfxSheetBlockCount; ++block) {
      if (IsGfxSheetBlockEmpty(data, block, 3)) {
        entry.empty_16x16_blocks.push_back(block);
      }
    }
    entry.all_empty = entry.empty_8x8 == 64;
    entry.sha1 = util::ComputeSha1Hex(data.data(), data.size()).substr(0, 12);
  }

  // Shared pointers and identical contents.
  std::map<uint32_t, std::vector<uint16_t>> by_pc;
  std::map<std::string, std::vector<uint16_t>> by_sha;
  for (const auto& entry : inventory.sheets) {
    if (entry.error.empty() || entry.pc != 0) {
      by_pc[entry.pc].push_back(entry.gfx);
    }
    if (!entry.sha1.empty() && !entry.all_empty) {
      by_sha[entry.sha1].push_back(entry.gfx);
    }
  }
  for (auto& entry : inventory.sheets) {
    for (uint16_t other : by_pc[entry.pc]) {
      if (other != entry.gfx) {
        entry.shares_pointer_with.push_back(other);
      }
    }
    if (!entry.sha1.empty() && !entry.all_empty) {
      for (uint16_t other : by_sha[entry.sha1]) {
        if (other != entry.gfx) {
          entry.same_content_as.push_back(other);
        }
      }
    }
  }

  // Group tables.
  auto read = [&bytes](size_t pc) -> uint8_t {
    return pc < bytes.size() ? bytes[pc] : 0;
  };
  for (int n = 0; n < kSpritesetCount; ++n) {
    std::array<uint8_t, 4> slots{};
    for (int j = 0; j < 4; ++j) {
      slots[j] = read(kSpritesetTable + n * 4 + j);
    }
    inventory.spritesets.push_back(slots);
  }
  for (int n = 0; n < kRoomBlocksetCount; ++n) {
    std::array<uint8_t, 4> slots{};
    for (int j = 0; j < 4; ++j) {
      slots[j] = read(kRoomBlocksetTable + n * 4 + j);
    }
    inventory.room_blocksets.push_back(slots);
  }
  const uint32_t main_pc = SnesToPc(read(kMainBlocksetPointer) |
                                    (read(kMainBlocksetPointer + 1) << 8));
  for (int n = 0; n < kMainBlocksetCount; ++n) {
    std::array<uint8_t, 8> slots{};
    for (int j = 0; j < 8; ++j) {
      slots[j] = read(main_pc + n * 8 + j);
    }
    inventory.main_blocksets.push_back(slots);
  }

  // Usage per sheet.
  for (auto& entry : inventory.sheets) {
    const int gfx = entry.gfx;
    const bool filter_world = options.window_world.has_value() &&
                              window.has_value() &&
                              window->ContainsSheet(entry.gfx);
    auto area_matches_world = [&](const OverworldAreaGfxInfo& info) {
      if (!filter_world) {
        return true;
      }
      return *options.window_world != GfxSheetWindowWorld::kDungeon &&
             info.world == static_cast<int>(*options.window_world);
    };
    auto& use = entry.usage;
    for (int n = 0; n < kMainBlocksetCount; ++n) {
      if (Contains(inventory.main_blocksets[n], gfx)) {
        use.main_blocksets.push_back(n);
      }
    }
    for (int n = 0; n < kRoomBlocksetCount; ++n) {
      if (Contains(inventory.room_blocksets[n], gfx)) {
        use.room_blocksets.push_back(n);
      }
    }
    for (const auto& [area, info] : areas) {
      if (area_matches_world(info) && Contains(info.static_graphics, gfx)) {
        use.ow_areas_static.push_back(area);
      }
    }
    if (entry.sprite_value.has_value()) {
      const int value = *entry.sprite_value;
      for (int n = 0; n < kSpritesetCount; ++n) {
        if (Contains(inventory.spritesets[n], value)) {
          use.spritesets.push_back(n);
        }
      }
      auto uses_set = [&use](int set) {
        return std::binary_search(use.spritesets.begin(), use.spritesets.end(),
                                  set);
      };
      for (const auto& [area, info] : areas) {
        if (area_matches_world(info) &&
            std::any_of(info.sprite_graphics.begin(),
                        info.sprite_graphics.end(), uses_set)) {
          use.ow_areas_sprite.push_back(area);
        }
      }
      if (!filter_world ||
          *options.window_world == GfxSheetWindowWorld::kDungeon) {
        for (const auto& [room, info] : rooms) {
          if (uses_set(info.SpriteRow())) {
            use.rooms_sprite.push_back(room);
          }
        }
      }
      if (auto it = options.sprite_value_labels.find(value);
          it != options.sprite_value_labels.end()) {
        entry.labels.assign(it->second.begin(), it->second.end());
      }
    }
    entry.unreferenced = !use.Any() && !entry.engine_loaded;
  }
  return inventory;
}

std::map<int, OverworldAreaGfxInfo> CollectOverworldAreaGfx(
    Rom& rom, GameData* game_data) {
  auto areas = CollectOverworldAreaGfxChecked(rom, game_data);
  if (!areas.ok()) {
    return {};
  }
  return *std::move(areas);
}

namespace {

// All graphics reports must see the same pages and inherited properties.
// Return the number of pages for which no metadata could be inspected.
template <typename Visitor>
absl::StatusOr<int> VisitStoredAreas(Rom& rom, GameData* game_data,
                                     Visitor visit) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  auto layout = rom.InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
    return absl::FailedPreconditionError(layout.error);
  }
  // Match Overworld::InitializeEntityMaps. Even the first 160 native maps
  // can have different parent bindings and sheets from the legacy tables.
  const auto native =
      rom::IsNativeSpecialOverworldLayout(layout)
          ? std::make_shared<const rom::LyraLayoutInspection>(std::move(layout))
          : nullptr;
  const int count = native ? native->capacity : kNumOverworldAreas;
  // A partial ROM may still have usable dungeon room headers.
  if (!native && rom.size() < (OverworldVersionHelper::GetVersion(rom) ==
                                       OverworldVersion::kVanilla
                                   ? 0x100000u
                                   : 0x200000u)) {
    return count;
  }
  for (int index = 0; index < count; ++index) {
    if (native) {
      ASSIGN_OR_RETURN(auto map, OverworldMap::CreateFromLayout(
                                     index, &rom, game_data, native));
      visit(index, map);
    } else {
      OverworldMap map(index, &rom, game_data);
      visit(index, map);
    }
  }
  return 0;
}

template <typename Visitor>
absl::StatusOr<int> VisitGroupAreas(Rom& rom, GameData& game_data,
                                    const Overworld* live, Visitor visit) {
  if (!live || !live->is_loaded()) {
    return VisitStoredAreas(rom, &game_data, visit);
  }
  int unavailable = 0;
  for (int id = 0; id < live->materialized_map_count(); ++id) {
    if (const auto* map = live->overworld_map(id)) {
      visit(id, *map);
    } else {
      ++unavailable;
    }
  }
  return unavailable;
}

}  // namespace

absl::StatusOr<std::map<int, OverworldAreaGfxInfo>>
CollectOverworldAreaGfxChecked(Rom& rom, GameData* game_data) {
  std::map<int, OverworldAreaGfxInfo> areas;
  auto collect = [&](int index, OverworldMap& map) {
    map.set_game_state(0);
    map.LoadAreaGraphics();
    OverworldAreaGfxInfo info;
    info.world = index < 0x40 ? 0 : (index < 0x80 ? 1 : 2);
    info.parent = map.parent();
    info.area_graphics = map.area_graphics();
    for (int i = 0; i < 3; ++i) {
      info.sprite_graphics[i] = map.sprite_graphics(i);
    }
    for (int i = 0; i < 16; ++i) {
      info.static_graphics[i] = map.static_graphics(i);
    }
    info.subscreen_overlay = map.subscreen_overlay();
    areas[index] = info;
  };
  ASSIGN_OR_RETURN(const int unavailable,
                   VisitStoredAreas(rom, game_data, collect));
  if (unavailable != 0) {
    return absl::FailedPreconditionError(
        "Incomplete overworld graphics metadata");
  }
  return areas;
}

bool HasDirectC9Row(const Rom& rom, bool project_override) {
  const auto& bytes = rom.vector();
  // An authoring project may supply the source contract. For a standalone
  // cartridge match the actual JSL target, allowing its location to move.
  constexpr size_t hook = 0xB647;
  // Only predict the project patch on its asserted original instruction span.
  // A different hook must stand on the compiled handler's own evidence.
  constexpr std::array<uint8_t, 9> original = {0xC8, 0xB7, 0x0D, 0x18, 0x69,
                                               0x40, 0x8D, 0xA3, 0x0A};
  if (project_override && bytes.size() >= hook + original.size() &&
      std::equal(original.begin(), original.end(), bytes.begin() + hook))
    return true;
  if (bytes.size() >= hook + 9 && bytes[hook] == 0x22) {
    const uint32_t address =
        bytes[hook + 1] | (bytes[hook + 2] << 8) | (bytes[hook + 3] << 16);
    constexpr std::array<uint8_t, 31> body = {
        0xC8, 0xB7, 0x0D, 0xC9, 0x22, 0xD0, 0x10, 0xA5, 0xA0, 0xC9, 0xC9,
        0xD0, 0x08, 0xA5, 0xA1, 0xD0, 0x04, 0xA9, 0x22, 0x80, 0x05, 0xA9,
        0x22, 0x18, 0x69, 0x40, 0x8F, 0xA3, 0x0A, 0x7E, 0x6B};
    const size_t pc = SnesToPc(address);
    return (address & 0x8000) && pc <= bytes.size() &&
           body.size() <= bytes.size() - pc &&
           std::equal(body.begin(), body.end(), bytes.begin() + pc);
  }
  return false;
}

std::map<int, RoomGfxInfo> CollectRoomGfx(const Rom& rom, bool direct_c9_row) {
  std::map<int, RoomGfxInfo> rooms;
  const auto& bytes = rom.vector();
  const auto layout = ResolveDungeonRoomLayout(bytes);
  if (!layout.ok()) {
    return rooms;
  }
  direct_c9_row = HasDirectC9Row(rom, direct_c9_row);
  for (int room = 0; room < layout->room_count; ++room) {
    // Compiled split-header ROMs replace the vanilla pointer operand with
    // a JSL. Use the same resolver as header editing, including split rooms.
    const auto header = ResolveRoomHeaderPc(bytes, room);
    if (!header.ok()) {
      continue;
    }
    const auto raw = bytes[*header + 3];
    rooms[room] = {bytes[*header + 2], raw,
                   direct_c9_row && RoomGfxInfo::IsWindmillHeader(room, raw)};
  }
  return rooms;
}

GfxGroupUsage FindSpritesetUsage(
    int spriteset, const std::map<int, OverworldAreaGfxInfo>& areas,
    const std::map<int, RoomGfxInfo>& rooms) {
  GfxGroupUsage usage;
  for (const auto& [area, info] : areas) {
    for (int state = 0; state < 3; ++state) {
      if (info.sprite_graphics[state] == spriteset) {
        usage.ow_areas_by_state[state].push_back(area);
      }
    }
  }
  for (const auto& [room, info] : rooms) {
    if (info.SpriteRow() == spriteset) {
      usage.rooms.push_back(room);
    }
  }
  return usage;
}

GfxGroupUsage FindRoomsetUsage(int roomset,
                               const std::map<int, OverworldAreaGfxInfo>& areas,
                               const std::map<int, RoomGfxInfo>& rooms) {
  GfxGroupUsage usage;
  for (const auto& [area, info] : areas) {
    if (info.area_graphics == roomset) {
      usage.ow_areas.push_back(area);
    }
  }
  for (const auto& [room, info] : rooms) {
    if (info.blockset == roomset) {
      usage.rooms.push_back(room);
    }
  }
  return usage;
}

absl::StatusOr<RoomsetUsageReport> DescribeRoomsetUsage(
    Rom& rom, GameData& game_data, int roomset,
    const std::map<int, RoomGfxInfo>& rooms, const Overworld* live_overworld) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (roomset < 0 || roomset >= static_cast<int>(kNumRoomBlocksets)) {
    return absl::InvalidArgumentError("Invalid roomset index");
  }
  if (!game_data.gfx_groups_loaded) {
    return absl::FailedPreconditionError("Graphics groups are not loaded");
  }
  if (live_overworld && live_overworld->rom() != &rom) {
    return absl::FailedPreconditionError(
        "Live overworld belongs to a different ROM");
  }

  RoomsetUsageReport report;
  report.uses_live_overworld =
      live_overworld != nullptr && live_overworld->is_loaded();
  const int room_count =
      rom.is_loaded() ? ResolveRoomCount(rom.vector()) : kNumDungeonRooms;
  std::map<int, RoomGfxInfo> scanned_rooms;
  for (const auto& [id, info] : rooms) {
    if (id >= 0 && id < room_count) {
      scanned_rooms.emplace(id, info);
    }
  }
  report.unscanned_rooms = room_count - scanned_rooms.size();

  std::map<int, OverworldAreaGfxInfo> scanned_areas;
  std::map<int, OverworldRoomsetSource> sources;
  auto record_area = [&](int id, const OverworldMap& map) {
    scanned_areas[id].area_graphics = map.area_graphics();
    sources.emplace(id, map.roomset_source());
  };
  ASSIGN_OR_RETURN(
      report.unscanned_ow_areas,
      VisitGroupAreas(rom, game_data, live_overworld, record_area));

  const GfxGroupUsage raw =
      FindRoomsetUsage(roomset, scanned_areas, scanned_rooms);
  report.rooms = raw.rooms;
  for (int id : raw.ow_areas) {
    switch (sources.at(id)) {
      case OverworldRoomsetSource::kSharedSessionGroup:
        report.ow_areas.push_back(id);
        break;
      case OverworldRoomsetSource::kCustomTileGroups:
        report.overridden_ow_areas.push_back(id);
        break;
      case OverworldRoomsetSource::kIndependentRomGroup:
        report.independent_ow_areas.push_back(id);
        break;
    }
  }
  return report;
}

absl::StatusOr<MainGroupUsageReport> DescribeMainGroupUsage(
    Rom& rom, GameData& game_data, int group, int slot,
    const std::map<int, RoomGfxInfo>& rooms,
    const std::map<int, uint8_t>& explicit_room_main,
    const Overworld* live_overworld) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (group < 0 || group >= static_cast<int>(kNumMainBlocksets) || slot < 0 ||
      slot >= 8) {
    return absl::InvalidArgumentError("Invalid main group or slot index");
  }
  if (!game_data.gfx_groups_loaded) {
    return absl::FailedPreconditionError("Graphics groups are not loaded");
  }
  if (live_overworld && live_overworld->rom() != &rom) {
    return absl::FailedPreconditionError(
        "Live overworld belongs to a different ROM");
  }

  MainGroupUsageReport report;
  report.slot7_bottom_half_only = slot == 7;
  report.uses_live_overworld =
      live_overworld != nullptr && live_overworld->is_loaded();
  const int room_count =
      rom.is_loaded() ? ResolveRoomCount(rom.vector()) : kNumDungeonRooms;
  int scanned_rooms = 0;
  for (const auto& [id, info] : rooms) {
    if (id < 0 || id >= room_count) {
      continue;
    }
    ++scanned_rooms;
    const auto explicit_it = explicit_room_main.find(id);
    const uint8_t requested =
        explicit_it == explicit_room_main.end() ? 0xFF : explicit_it->second;
    const auto resolved =
        ResolveRoomMainBlockset(id, info.blockset, requested, game_data);
    if (resolved.main_blockset != group) {
      continue;
    }
    if (slot >= 3 && slot <= 6 &&
        info.blockset < game_data.room_blockset_ids.size() &&
        game_data.room_blockset_ids[info.blockset][slot - 3] != 0) {
      report.overridden_rooms.push_back(id);
      continue;
    }
    switch (resolved.source) {
      case RoomMainBlocksetSource::kExplicitPreview:
        report.explicit_preview_rooms.push_back(id);
        break;
      case RoomMainBlocksetSource::kDirectDefault:
        report.direct_default_rooms.push_back(id);
        break;
      case RoomMainBlocksetSource::kInferredDefault:
        report.inferred_default_rooms.push_back(id);
        break;
      case RoomMainBlocksetSource::kHeaderFallback:
      case RoomMainBlocksetSource::kZeroFallback:
        report.fallback_rooms.push_back(id);
        break;
    }
  }
  report.unscanned_rooms = room_count - scanned_rooms;

  auto record_area = [&](int id, const OverworldMap& map) {
    const auto provenance = map.MainSlotProvenance(slot);
    if (provenance.main_group_id != group) {
      return;
    }
    switch (provenance.source) {
      case OverworldMainSlotSource::kSharedSessionGroup:
        report.ow_areas.push_back(id);
        break;
      case OverworldMainSlotSource::kAreaOverride:
      case OverworldMainSlotSource::kCustomTileGroups:
        report.overridden_ow_areas.push_back(id);
        break;
      case OverworldMainSlotSource::kIndependentRomGroup:
        report.independent_ow_areas.push_back(id);
        break;
    }
  };
  ASSIGN_OR_RETURN(
      report.unscanned_ow_areas,
      VisitGroupAreas(rom, game_data, live_overworld, record_area));
  return report;
}

const char* GfxSheetInventoryKindName(GfxSheetStorageKind kind) {
  switch (kind) {
    case GfxSheetStorageKind::kCompressed3bpp:
      return "3bpp-lz2";
    case GfxSheetStorageKind::kRaw3bpp:
      return "3bpp-raw";
    case GfxSheetStorageKind::kCompressed2bpp:
      return "2bpp";
  }
  return "unknown";
}

nlohmann::json GfxSheetInventoryToJson(const GfxSheetInventory& inventory) {
  using nlohmann::json;
  json out = json::object();

  json sheets = json::array();
  for (const auto& entry : inventory.sheets) {
    json sheet = json::object();
    sheet["gfx"] = entry.gfx;
    sheet["hex"] = absl::StrFormat("0x%02X", entry.gfx);
    sheet["pc"] = absl::StrFormat("0x%06X", entry.pc);
    sheet["kind"] = GfxSheetInventoryKindName(entry.kind);
    if (entry.sprite_value.has_value()) {
      sheet["sprite_value"] = absl::StrFormat("0x%02X", *entry.sprite_value);
    }
    if (entry.error.empty()) {
      sheet["stored_bytes"] = entry.stored_bytes.has_value()
                                  ? json(*entry.stored_bytes)
                                  : json(nullptr);
    }
    if (entry.has_block_stats) {
      sheet["empty_8x8"] = entry.empty_8x8;
      sheet["empty_16x16"] = entry.empty_16x16_blocks.size();
      sheet["empty_16x16_blocks"] = entry.empty_16x16_blocks;
      sheet["all_empty"] = entry.all_empty;
      sheet["sha1"] = entry.sha1;
      sheet["free_16x16_blocks"] = entry.FreeBlocks();
    }
    if (!entry.error.empty()) {
      sheet["error"] = entry.error;
    }
    if (entry.reserved) {
      sheet["reserved"] = "reserved by project config";
    }
    if (entry.flagged) {
      sheet["flagged"] = "needs owner approval before use";
    }
    if (!entry.reserved_blocks.empty()) {
      sheet["reserved_blocks"] = entry.reserved_blocks;
    }
    if (entry.engine_loaded) {
      sheet["engine_loaded"] = true;
    }
    sheet["shares_pointer_with"] = entry.shares_pointer_with;
    if (!entry.sha1.empty() && !entry.all_empty) {
      sheet["same_content_as"] = entry.same_content_as;
    }
    json usage = json::object();
    usage["main_blocksets"] = entry.usage.main_blocksets;
    usage["room_blocksets"] = entry.usage.room_blocksets;
    usage["ow_areas_static"] = entry.usage.ow_areas_static;
    if (entry.sprite_value.has_value()) {
      usage["spritesets"] = entry.usage.spritesets;
      usage["ow_areas_sprite"] = entry.usage.ow_areas_sprite;
      usage["rooms_sprite"] = entry.usage.rooms_sprite;
    }
    sheet["usage"] = std::move(usage);
    if (!entry.labels.empty()) {
      sheet["labels"] = entry.labels;
    }
    sheet["unreferenced"] = entry.unreferenced;
    sheets.push_back(std::move(sheet));
  }
  if (inventory.has_window) {
    out["window_present"] = true;
    if (inventory.window_world.has_value()) {
      out["window_world"] =
          std::string(GfxSheetWindowWorldName(*inventory.window_world));
    }
  }
  out["sheets"] = std::move(sheets);

  auto table = [](const auto& rows) {
    json object = json::object();
    for (size_t n = 0; n < rows.size(); ++n) {
      object[std::to_string(n)] =
          std::vector<int>(rows[n].begin(), rows[n].end());
    }
    return object;
  };
  out["spritesets"] = table(inventory.spritesets);
  out["main_blocksets"] = table(inventory.main_blocksets);
  out["room_blocksets"] = table(inventory.room_blocksets);

  static constexpr const char* kWorlds[] = {"Light", "Dark", "Special"};
  json areas = json::object();
  for (const auto& [index, info] : inventory.overworld_areas) {
    areas[std::to_string(index)] = {
        {"world", kWorlds[std::clamp(info.world, 0, 2)]},
        {"parent", absl::StrFormat("0x%02X", info.parent)},
        {"static_graphics", std::vector<int>(info.static_graphics.begin(),
                                             info.static_graphics.end())},
        {"sprite_graphics", std::vector<int>(info.sprite_graphics.begin(),
                                             info.sprite_graphics.end())},
        {"area_graphics", absl::StrFormat("0x%02X", info.area_graphics)},
    };
  }
  out["overworld_areas"] = std::move(areas);

  json rooms = json::object();
  for (const auto& [index, info] : inventory.rooms) {
    rooms[std::to_string(index)] = {{"blockset", info.blockset},
                                    {"spriteset", info.spriteset}};
  }
  out["rooms"] = std::move(rooms);
  return out;
}

std::map<uint8_t, std::set<std::string>> ParseSpritesetLabelCsv(
    const std::string& csv_text) {
  static const std::regex kCell(R"(^\s*0x([0-9A-Fa-f]{2})\s+([^\n]+))");
  std::map<uint8_t, std::set<std::string>> labels;
  for (const auto& row : ParseCsv(csv_text)) {
    for (size_t column = 2; column < 6 && column < row.size(); ++column) {
      std::smatch match;
      if (!std::regex_search(row[column], match, kCell)) {
        continue;
      }
      std::string name = match[2].str();
      while (!name.empty() &&
             std::isspace(static_cast<unsigned char>(name.back()))) {
        name.pop_back();
      }
      const auto value =
          static_cast<uint8_t>(std::stoi(match[1].str(), nullptr, 16));
      labels[value].insert(std::move(name));
    }
  }
  return labels;
}

}  // namespace yaze::zelda3
