#ifndef YAZE_APP_ZELDA3_OVERWORLD_OVERWORLD_DOOR_CATALOG_H
#define YAZE_APP_ZELDA3_OVERWORLD_OVERWORLD_DOOR_CATALOG_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/overworld/overworld_entrance.h"

namespace yaze::zelda3 {

class Overworld;

// Vanilla ALTTP ROM addresses (LoROM SNES -> PC via SnesToPc):
//   ValidDoorTypes_low  : $1BB8BF -> 0x0DB8BF (0x2C words = 0x58 bytes)
//   ValidDoorTypes_high : $1BB917 -> 0x0DB917 (0x2C words = 0x58 bytes)
//   Map32UpdateTiles    : $02ACDA..$02AD39 -> 0x012CDA..0x012D39 (12 entries)
inline constexpr uint32_t kValidDoorTypesLowSnes = 0x1BB8BF;
inline constexpr uint32_t kValidDoorTypesHighSnes = 0x1BB917;
inline constexpr int kValidDoorTypesCount = kNumEntranceTileTypes;  // 0x2C (44)

inline constexpr uint32_t kMap32UpdateTilesSnes = 0x02ACDA;
inline constexpr uint32_t kMap32UpdateTilesEndPc = 0x012D39;
inline constexpr int kNumMap32UpdateTilesEntries = 12;

// Vanilla bank_1B immediate open-door Tile16 IDs for wooden & bombable doors.
inline constexpr uint32_t kWoodenDoorOpenLeftOpcodeSnes = 0x1BBC64;
inline constexpr uint32_t kWoodenDoorOpenRightOpcodeSnes = 0x1BBC6B;
inline constexpr std::array<uint16_t, 2> kVanillaWoodenDoorOpenTile16 = {
    0x0DA4, 0x0DA6};
inline constexpr std::array<uint16_t, 2> kVanillaBombableDoorOpenTile16 = {
    0x0DB4, 0x0DB5};

// Top-row Tile8 trigger words matched against Map16Definitions+2 (tile1_) and
// the adjacent right Map16Definitions+0 (tile0_) with mask 0x41FF.
inline constexpr uint16_t kDoorTriggerTopMask = 0x41FF;
inline constexpr uint16_t kDoorTriggerBottomMask = 0x01FF;
inline constexpr std::array<uint16_t, 3> kDoorLeftTopRightTriggerWords = {
    0x00E9, 0x0149, 0x0169};
inline constexpr std::array<uint16_t, 3> kDoorRightTopLeftTriggerWords = {
    0x40E9, 0x4149, 0x4169};

struct DoorAnimationEntry {
  int rom_index = 0;
  uint32_t snes_address = 0;
  uint32_t pc_offset = 0;
  std::string label;
  // Row-major 2x2 Tile16 quad: [0]=top-left, [1]=top-right, [2]=bottom-left,
  // [3]=bottom-right.
  std::array<uint16_t, 4> tile16_ids = {};
};

struct Map32UpdateTilesTable {
  std::array<DoorAnimationEntry, kNumMap32UpdateTilesEntries> entries{};
};

enum class DoorAnimationSequenceId {
  kSanctuaryDoor = 0,
  kCastlePalaceDoor = 1,
  kBigRockImprint = 2,
  kGraveCorpse = 3,
  kGraveStairs = 4,
  kGravePit = 5,
  kCaveStairs = 6,
  kWoodenDoorRef = 7,
};

struct DoorAnimationSequenceSpec {
  DoorAnimationSequenceId id = DoorAnimationSequenceId::kSanctuaryDoor;
  std::string name;
  std::string description;
  // Indices into Map32UpdateTilesTable::entries (empty for static ref seqs).
  std::vector<int> frame_entry_indices;
  bool is_2x1_reference = false;
};

struct OverworldDoorCatalog {
  OverworldEntranceTileTypes valid_door_types{};
  Map32UpdateTilesTable animation_tiles{};
  std::array<uint16_t, 2> wooden_door_open_tiles = kVanillaWoodenDoorOpenTile16;
  bool wooden_door_rom_verified = false;
};

struct DoorTriggerPlacement {
  int screen_id = 0;
  int local_x = 0;
  int local_y = 0;
  int world_x = 0;
  int world_y = 0;
};

struct DoorTriggerMatch {
  uint16_t tile16_id = 0;
  uint16_t top_left_word = 0;
  uint16_t top_right_word = 0;
  uint16_t bottom_left_word = 0;
  uint16_t bottom_right_word = 0;
  bool matched_standard_left_half = false;
  bool matched_standard_right_half = false;
  std::optional<int> valid_door_type_index;
  std::string match_rule;
  std::vector<DoorTriggerPlacement> placements;
};

struct AreaDoorTriggerScan {
  int requested_map_id = 0;
  int parent_map_id = 0;
  std::vector<int> area_screen_ids;
  std::vector<DoorTriggerMatch> matches;
};

absl::StatusOr<OverworldEntranceTileTypes> LoadValidDoorTypes(const Rom* rom);
absl::Status SaveValidDoorTypes(Rom* rom,
                                const OverworldEntranceTileTypes& table);

absl::StatusOr<Map32UpdateTilesTable> LoadMap32UpdateTiles(const Rom* rom);
absl::Status SaveMap32UpdateTiles(Rom* rom, const Map32UpdateTilesTable& table);

std::vector<DoorAnimationSequenceSpec> GetDoorAnimationSequences();

absl::StatusOr<OverworldDoorCatalog> LoadOverworldDoorCatalog(const Rom* rom);
absl::Status SaveOverworldDoorCatalog(Rom* rom,
                                      const OverworldDoorCatalog& catalog);

AreaDoorTriggerScan ScanAreaDoorTriggerTiles(
    const Overworld& overworld, int map_id,
    const OverworldEntranceTileTypes& valid_doors,
    bool include_unplaced_tile16_defs = true);

}  // namespace yaze::zelda3

#endif  // YAZE_APP_ZELDA3_OVERWORLD_OVERWORLD_DOOR_CATALOG_H
