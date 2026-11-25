#include "zelda3/overworld/overworld_door_catalog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/types/snes_tile.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

constexpr std::array<const char*, kNumMap32UpdateTilesEntries>
    kMap32UpdateTileLabels = {
        "Sanctuary Doors: Half Open",       // 0: $02ACDA
        "Sanctuary Doors: 2/3 Open",        // 1: $02ACE2
        "Sanctuary Doors: Fully Open",      // 2: $02ACEA
        "Castle / Palace Doors: 2/3 Open",  // 3: $02ACF2
        "Castle / Palace Doors: Open",      // 4: $02ACFA
        "Big Rock Imprint",                 // 5: $02AD02
        "Open Grave w/ Corpse (Bottom)",    // 6: $02AD0A
        "Open Grave w/ Stairs (Bottom)",    // 7: $02AD12
        "Open Grave w/ Corpse (Top)",       // 8: $02AD1A
        "Open Grave w/ Stairs (Top)",       // 9: $02AD22
        "Stairs to Cave",                   // 10: $02AD2A
        "Open Grave w/ Pit (Bottom)",       // 11: $02AD32
};

absl::Status ValidateDoorTableBounds(const Rom* rom, uint32_t low_pc,
                                     uint32_t high_pc, size_t byte_len) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError(
        "ROM must be loaded to access overworld door tables");
  }
  if (static_cast<size_t>(low_pc) + byte_len > rom->size() ||
      static_cast<size_t>(high_pc) + byte_len > rom->size()) {
    return absl::OutOfRangeError(
        "ROM size is smaller than vanilla ValidDoorTypes offsets");
  }
  return absl::OkStatus();
}

absl::Status ValidateAnimationTableBounds(const Rom* rom, uint32_t base_pc,
                                          size_t byte_len) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError(
        "ROM must be loaded to access Map32UpdateTiles door animations");
  }
  if (static_cast<size_t>(base_pc) + byte_len > rom->size()) {
    return absl::OutOfRangeError(
        "ROM size is smaller than vanilla Map32UpdateTiles table");
  }
  return absl::OkStatus();
}

const char* TopTriggerWordLabel(uint16_t masked_word) {
  switch (masked_word) {
    case 0x00E9:
      return "Wooden Left ($00E9)";
    case 0x40E9:
      return "Wooden Right ($40E9)";
    case 0x0149:
      return "Sanctuary Left ($0149)";
    case 0x4149:
      return "Sanctuary Right ($4149)";
    case 0x0169:
      return "Castle/Palace Left ($0169)";
    case 0x4169:
      return "Castle/Palace Right ($4169)";
    default:
      return nullptr;
  }
}

std::vector<int> CollectAreaScreenIds(const Overworld& overworld,
                                      int* out_parent_map_id) {
  int parent_id = *out_parent_map_id;
  const int map_count = overworld.materialized_map_count();
  if (parent_id < 0 || parent_id >= map_count) {
    return {std::max(0, parent_id)};
  }

  const auto* map = overworld.overworld_map(parent_id);
  if (map == nullptr) {
    return {parent_id};
  }
  if (map->parent() >= 0 && map->parent() != 0xFF &&
      map->parent() < map_count) {
    parent_id = map->parent();
    map = overworld.overworld_map(parent_id);
  }
  *out_parent_map_id = parent_id;
  if (map == nullptr) {
    return {parent_id};
  }

  const int world = (parent_id < 0x40) ? 0 : (parent_id < 0x80 ? 1 : 2);
  const int world_base = world * 0x40;
  const int local = parent_id - world_base;

  std::vector<int> candidates = {parent_id};
  switch (map->area_size()) {
    case AreaSizeEnum::SmallArea:
      break;
    case AreaSizeEnum::WideArea:
      if ((local % 8) < 7) {
        candidates.push_back(parent_id + 1);
      }
      break;
    case AreaSizeEnum::TallArea:
      if ((local / 8) < 7) {
        candidates.push_back(parent_id + 8);
      }
      break;
    case AreaSizeEnum::LargeArea:
      if ((local % 8) < 7) {
        candidates.push_back(parent_id + 1);
      }
      if ((local / 8) < 7) {
        candidates.push_back(parent_id + 8);
      }
      if ((local % 8) < 7 && (local / 8) < 7) {
        candidates.push_back(parent_id + 9);
      }
      break;
  }

  std::vector<int> screens;
  for (int id : candidates) {
    if (id >= 0 && id < map_count) {
      screens.push_back(id);
    }
  }
  return screens;
}

const OverworldBlockset& BlocksetForMap(const OverworldMapTiles& tiles,
                                        int screen_id) {
  if (screen_id < 0x40) {
    return tiles.light_world;
  }
  if (screen_id < 0x80) {
    return tiles.dark_world;
  }
  return tiles.special_world;
}

}  // namespace

absl::StatusOr<OverworldEntranceTileTypes> LoadValidDoorTypes(const Rom* rom) {
  const uint32_t low_pc = SnesToPc(kValidDoorTypesLowSnes);
  const uint32_t high_pc = SnesToPc(kValidDoorTypesHighSnes);
  constexpr size_t kTableBytes =
      static_cast<size_t>(kValidDoorTypesCount) * sizeof(uint16_t);
  RETURN_IF_ERROR(ValidateDoorTableBounds(rom, low_pc, high_pc, kTableBytes));

  OverworldEntranceTileTypes table{};
  for (int i = 0; i < kValidDoorTypesCount; ++i) {
    ASSIGN_OR_RETURN(auto low_val,
                     rom->ReadWord(static_cast<int>(low_pc) + i * 2));
    ASSIGN_OR_RETURN(auto high_val,
                     rom->ReadWord(static_cast<int>(high_pc) + i * 2));
    table.low[i] = low_val;
    table.high[i] = high_val;
  }
  return table;
}

absl::Status SaveValidDoorTypes(Rom* rom,
                                const OverworldEntranceTileTypes& table) {
  const uint32_t low_pc = SnesToPc(kValidDoorTypesLowSnes);
  const uint32_t high_pc = SnesToPc(kValidDoorTypesHighSnes);
  constexpr size_t kTableBytes =
      static_cast<size_t>(kValidDoorTypesCount) * sizeof(uint16_t);
  RETURN_IF_ERROR(ValidateDoorTableBounds(rom, low_pc, high_pc, kTableBytes));

  for (int i = 0; i < kValidDoorTypesCount; ++i) {
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(low_pc) + i * 2, table.low[i]));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(high_pc) + i * 2, table.high[i]));
  }
  return absl::OkStatus();
}

absl::StatusOr<Map32UpdateTilesTable> LoadMap32UpdateTiles(const Rom* rom) {
  const uint32_t base_pc = SnesToPc(kMap32UpdateTilesSnes);
  constexpr size_t kEntryBytes = 4 * sizeof(uint16_t);
  constexpr size_t kTableBytes =
      static_cast<size_t>(kNumMap32UpdateTilesEntries) * kEntryBytes;
  RETURN_IF_ERROR(ValidateAnimationTableBounds(rom, base_pc, kTableBytes));

  Map32UpdateTilesTable table;
  for (int i = 0; i < kNumMap32UpdateTilesEntries; ++i) {
    DoorAnimationEntry& entry = table.entries[i];
    entry.rom_index = i;
    entry.snes_address =
        kMap32UpdateTilesSnes + static_cast<uint32_t>(i * kEntryBytes);
    entry.pc_offset = base_pc + static_cast<uint32_t>(i * kEntryBytes);
    entry.label = kMap32UpdateTileLabels[i];
    for (int word_idx = 0; word_idx < 4; ++word_idx) {
      ASSIGN_OR_RETURN(
          entry.tile16_ids[word_idx],
          rom->ReadWord(static_cast<int>(entry.pc_offset) + word_idx * 2));
    }
  }
  return table;
}

absl::Status SaveMap32UpdateTiles(Rom* rom,
                                  const Map32UpdateTilesTable& table) {
  const uint32_t base_pc = SnesToPc(kMap32UpdateTilesSnes);
  constexpr size_t kEntryBytes = 4 * sizeof(uint16_t);
  constexpr size_t kTableBytes =
      static_cast<size_t>(kNumMap32UpdateTilesEntries) * kEntryBytes;
  RETURN_IF_ERROR(ValidateAnimationTableBounds(rom, base_pc, kTableBytes));

  for (int i = 0; i < kNumMap32UpdateTilesEntries; ++i) {
    const uint32_t entry_pc = base_pc + static_cast<uint32_t>(i * kEntryBytes);
    for (int word_idx = 0; word_idx < 4; ++word_idx) {
      RETURN_IF_ERROR(rom->WriteShort(static_cast<int>(entry_pc) + word_idx * 2,
                                      table.entries[i].tile16_ids[word_idx]));
    }
  }
  return absl::OkStatus();
}

std::vector<DoorAnimationSequenceSpec> GetDoorAnimationSequences() {
  return {
      {
          DoorAnimationSequenceId::kSanctuaryDoor,
          "Sanctuary Door Open (2x2)",
          "Map32UpdateTiles entries 0..2: half, 2/3, and fully open double "
          "door",
          {0, 1, 2},
          false,
      },
      {
          DoorAnimationSequenceId::kCastlePalaceDoor,
          "Castle / Palace Door Open (2x2)",
          "Map32UpdateTiles entries 3..4: 2/3 and fully open palace door",
          {3, 4},
          false,
      },
      {
          DoorAnimationSequenceId::kBigRockImprint,
          "Big Rock Imprint (2x2)",
          "Map32UpdateTiles entry 5: revealed tile under lifted rock",
          {5},
          false,
      },
      {
          DoorAnimationSequenceId::kGraveCorpse,
          "Grave Reveal w/ Corpse (2x2)",
          "Map32UpdateTiles entries 8 (top) and 6 (bottom)",
          {8, 6},
          false,
      },
      {
          DoorAnimationSequenceId::kGraveStairs,
          "Grave Reveal w/ Stairs (2x2)",
          "Map32UpdateTiles entries 9 (top) and 7 (bottom)",
          {9, 7},
          false,
      },
      {
          DoorAnimationSequenceId::kGravePit,
          "Grave Reveal w/ Pit (Bottom 2x2)",
          "Map32UpdateTiles entry 11: bottom pit half",
          {11},
          false,
      },
      {
          DoorAnimationSequenceId::kCaveStairs,
          "Cave Stairs Reveal (2x2)",
          "Map32UpdateTiles entry 10: stairs to cave",
          {10},
          false,
      },
      {
          DoorAnimationSequenceId::kWoodenDoorRef,
          "Wooden Door Open Reference (2x1)",
          "Bank $1B immediate LDA #$0DA4 / #$0DA6 open wooden door pair",
          {},
          true,
      },
  };
}

absl::StatusOr<OverworldDoorCatalog> LoadOverworldDoorCatalog(const Rom* rom) {
  OverworldDoorCatalog catalog;
  ASSIGN_OR_RETURN(catalog.valid_door_types, LoadValidDoorTypes(rom));
  ASSIGN_OR_RETURN(catalog.animation_tiles, LoadMap32UpdateTiles(rom));

  const uint32_t left_op_pc = SnesToPc(kWoodenDoorOpenLeftOpcodeSnes);
  const uint32_t right_op_pc = SnesToPc(kWoodenDoorOpenRightOpcodeSnes);
  if (static_cast<size_t>(right_op_pc) + 3 <= rom->size()) {
    auto left_op = rom->ReadByte(static_cast<int>(left_op_pc));
    auto right_op = rom->ReadByte(static_cast<int>(right_op_pc));
    if (left_op.ok() && right_op.ok() && *left_op == 0xA9 &&
        *right_op == 0xA9) {
      auto left_tile = rom->ReadWord(static_cast<int>(left_op_pc + 1));
      auto right_tile = rom->ReadWord(static_cast<int>(right_op_pc + 1));
      if (left_tile.ok() && right_tile.ok()) {
        catalog.wooden_door_open_tiles = {*left_tile, *right_tile};
        catalog.wooden_door_rom_verified = true;
      }
    }
  }
  return catalog;
}

absl::Status SaveOverworldDoorCatalog(Rom* rom,
                                      const OverworldDoorCatalog& catalog) {
  RETURN_IF_ERROR(SaveValidDoorTypes(rom, catalog.valid_door_types));
  RETURN_IF_ERROR(SaveMap32UpdateTiles(rom, catalog.animation_tiles));
  return absl::OkStatus();
}

AreaDoorTriggerScan ScanAreaDoorTriggerTiles(
    const Overworld& overworld, int map_id,
    const OverworldEntranceTileTypes& valid_doors,
    bool include_unplaced_tile16_defs) {
  AreaDoorTriggerScan scan;
  scan.requested_map_id = map_id;
  scan.parent_map_id = map_id;
  scan.area_screen_ids = CollectAreaScreenIds(overworld, &scan.parent_map_id);

  std::vector<gfx::Tile16> area_tiles16 =
      overworld.Tiles16ForMap(scan.parent_map_id);
  if (area_tiles16.empty()) {
    area_tiles16 = overworld.tiles16();
  }
  if (area_tiles16.empty()) {
    return scan;
  }

  std::unordered_map<uint16_t, size_t> match_index_by_tile16;
  for (size_t id = 0; id < area_tiles16.size(); ++id) {
    const gfx::Tile16& t16 = area_tiles16[id];
    const uint16_t t0_word = gfx::TileInfoToWord(t16.tiles_info[0]);
    const uint16_t t1_word = gfx::TileInfoToWord(t16.tiles_info[1]);
    const uint16_t t2_word = gfx::TileInfoToWord(t16.tiles_info[2]);
    const uint16_t t3_word = gfx::TileInfoToWord(t16.tiles_info[3]);

    const uint16_t left_top_right = t1_word & kDoorTriggerTopMask;
    const uint16_t right_top_left = t0_word & kDoorTriggerTopMask;
    const uint16_t bot_left = t2_word & kDoorTriggerBottomMask;
    const uint16_t bot_right = t3_word & kDoorTriggerBottomMask;

    const char* left_label = TopTriggerWordLabel(left_top_right);
    const char* right_label = TopTriggerWordLabel(right_top_left);
    const bool matched_left =
        std::find(kDoorLeftTopRightTriggerWords.begin(),
                  kDoorLeftTopRightTriggerWords.end(),
                  left_top_right) != kDoorLeftTopRightTriggerWords.end();
    const bool matched_right =
        std::find(kDoorRightTopLeftTriggerWords.begin(),
                  kDoorRightTopLeftTriggerWords.end(),
                  right_top_left) != kDoorRightTopLeftTriggerWords.end();

    std::optional<int> valid_pair_idx;
    if (bot_left != 0 || bot_right != 0) {
      for (int entry_idx = 0; entry_idx < kValidDoorTypesCount; ++entry_idx) {
        if ((valid_doors.low[entry_idx] & kDoorTriggerBottomMask) == bot_left &&
            (valid_doors.high[entry_idx] & kDoorTriggerBottomMask) ==
                bot_right) {
          valid_pair_idx = entry_idx;
          break;
        }
      }
    }

    if (!matched_left && !matched_right && !valid_pair_idx.has_value()) {
      continue;
    }

    std::vector<std::string> rules;
    if (matched_left && left_label != nullptr) {
      rules.push_back(absl::StrFormat("TopRight=%s", left_label));
    }
    if (matched_right && right_label != nullptr) {
      rules.push_back(absl::StrFormat("TopLeft=%s", right_label));
    }
    if (valid_pair_idx.has_value()) {
      rules.push_back(absl::StrFormat("ValidDoorTypes[%d] ($%03X/$%03X)",
                                      *valid_pair_idx, bot_left, bot_right));
    }

    DoorTriggerMatch match;
    match.tile16_id = static_cast<uint16_t>(id);
    match.top_left_word = t0_word;
    match.top_right_word = t1_word;
    match.bottom_left_word = t2_word;
    match.bottom_right_word = t3_word;
    match.matched_standard_left_half = matched_left;
    match.matched_standard_right_half = matched_right;
    match.valid_door_type_index = valid_pair_idx;
    match.match_rule = absl::StrJoin(rules, " + ");

    match_index_by_tile16.emplace(match.tile16_id, scan.matches.size());
    scan.matches.push_back(std::move(match));
  }

  const OverworldMapTiles tiles = overworld.map_tiles();
  for (int screen_id : scan.area_screen_ids) {
    const auto& blockset = BlocksetForMap(tiles, screen_id);
    if (blockset.empty()) {
      continue;
    }
    const int world_base =
        (screen_id < 0x40) ? 0 : (screen_id < 0x80 ? 0x40 : 0x80);
    const int local_screen = screen_id - world_base;
    const int origin_tile_x = (local_screen % 8) * 32;
    const int origin_tile_y = (local_screen / 8) * 32;

    for (int ly = 0; ly < 32; ++ly) {
      for (int lx = 0; lx < 32; ++lx) {
        const size_t wx = static_cast<size_t>(origin_tile_x + lx);
        const size_t wy = static_cast<size_t>(origin_tile_y + ly);
        if (wx >= blockset.size() || wy >= blockset[wx].size()) {
          continue;
        }
        const uint16_t tile_id = blockset[wx][wy];
        const auto it = match_index_by_tile16.find(tile_id);
        if (it == match_index_by_tile16.end()) {
          continue;
        }
        scan.matches[it->second].placements.push_back(DoorTriggerPlacement{
            .screen_id = screen_id,
            .local_x = lx,
            .local_y = ly,
            .world_x = static_cast<int>(wx),
            .world_y = static_cast<int>(wy),
        });
      }
    }
  }

  if (!include_unplaced_tile16_defs) {
    scan.matches.erase(std::remove_if(scan.matches.begin(), scan.matches.end(),
                                      [](const DoorTriggerMatch& m) {
                                        return m.placements.empty();
                                      }),
                       scan.matches.end());
  } else {
    // Sort placed door triggers first, then by Tile16 ID.
    std::stable_sort(scan.matches.begin(), scan.matches.end(),
                     [](const DoorTriggerMatch& a, const DoorTriggerMatch& b) {
                       const bool a_placed = !a.placements.empty();
                       const bool b_placed = !b.placements.empty();
                       if (a_placed != b_placed) {
                         return a_placed;
                       }
                       return a.tile16_id < b.tile16_id;
                     });
  }

  return scan;
}

}  // namespace yaze::zelda3
