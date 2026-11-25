#ifndef YAZE_APP_ZELDA3_OVERWORLD_ENTRANCE_H
#define YAZE_APP_ZELDA3_OVERWORLD_ENTRANCE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/rom_settings.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/common.h"

namespace yaze::zelda3 {

// EXPANDED to 0x78000 to 0x7A000
constexpr int kEntranceRoomEXP = 0x078000;
constexpr int kEntranceScrollEdgeEXP = 0x078200;
constexpr int kEntranceCameraYEXP = 0x078A00;
constexpr int kEntranceCameraXEXP = 0x078C00;
constexpr int kEntranceYPositionEXP = 0x078E00;
constexpr int kEntranceXPositionEXP = 0x079000;
constexpr int kEntranceCameraYTriggerEXP = 0x079200;
constexpr int kEntranceCameraXTriggerEXP = 0x079400;
constexpr int kEntranceBlocksetEXP = 0x079600;
constexpr int kEntranceFloorEXP = 0x079700;
constexpr int kEntranceDungeonEXP = 0x079800;
constexpr int kEntranceDoorEXP = 0x079900;
constexpr int kEntranceLadderBgEXP = 0x079A00;
constexpr int kEntranceScrollingEXP = 0x079B00;
constexpr int kEntranceScrollQuadrantEXP = 0x079C00;
constexpr int kEntranceExitEXP = 0x079D00;
constexpr int kEntranceMusicEXP = 0x079F00;
constexpr int kEntranceExtraEXP = 0x07A000;
constexpr int kEntranceTotalEXP = 0xFF;
constexpr int kEntranceTotal = 0x84;
constexpr int kEntranceLinkSpawn = 0x00;
constexpr int kEntranceNorthTavern = 0x43;
constexpr int kEntranceEXP = 0x07F000;

constexpr int kEntranceCameraY = 0x014D45;  // 0x14AA9 // 2bytes each room
constexpr int kEntranceCameraX = 0x014E4F;  // 0x14BB3 // 2bytes

constexpr int kNumOverworldEntrances = 129;
constexpr int kNumOverworldHoles = 0x13;

constexpr int kOverworldEntranceMap = 0xDB96F;
constexpr int kOverworldEntrancePos = 0xDBA71;
constexpr int kOverworldEntranceEntranceId = 0xDBB73;

constexpr int kOverworldEntranceMapExpanded = 0x0DB55F;
constexpr int kOverworldEntrancePosExpanded = 0x0DB35F;
constexpr int kOverworldEntranceEntranceIdExpanded = 0x0DB75F;

constexpr int kOverworldEntranceExpandedFlagPos = 0x0DB895;  // 0xB8

inline int GetOverworldEntranceMapExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldEntranceMapExpanded,
      kOverworldEntranceMapExpanded));
}

inline int GetOverworldEntrancePosExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldEntrancePosExpanded,
      kOverworldEntrancePosExpanded));
}

inline int GetOverworldEntranceIdExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldEntranceIdExpanded,
      kOverworldEntranceEntranceIdExpanded));
}

inline int GetOverworldEntranceFlagExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldEntranceFlagExpanded,
      kOverworldEntranceExpandedFlagPos));
}

// (0x13 entries, 2 bytes each) modified(less 0x400)
// map16 coordinates for each hole
constexpr int kOverworldHolePos = 0xDB800;

// (0x13 entries, 2 bytes each) corresponding
// area numbers for each hole
constexpr int kOverworldHoleArea = 0xDB826;

//(0x13 entries, 1 byte each)  corresponding entrance numbers
constexpr int kOverworldHoleEntrance = 0xDB84C;

// OWEntrances Expansion

// Instructions for editors
// if byte at (PC) address 0xDB895 == B8 then it is vanilla
// Load normal overworld entrances data
// Otherwise load from the expanded space
// When saving just save in expanded space 256 values for each
// (PC Addresses) - you can find snes address at the orgs below
// 0x0DB35F = (short) Map16 tile address (mapPos in ZS)
// 0x0DB55F = (short) Screen ID (MapID in ZS)
// 0x0DB75F = (byte)  Entrance leading to (EntranceID in ZS)

// *Important* the Screen ID now also require bit 0x8000 (15) being set to tell
// entrance is a hole
class OverworldEntrance : public GameEntity {
 public:
  uint16_t map_pos_ = 0;
  uint8_t entrance_id_ = 0;
  bool is_hole_ = false;
  bool deleted = false;
  // Stable authoring identity, separate from the runtime table row/target ID.
  std::optional<uint32_t> authoring_placement_id;

  OverworldEntrance() { entity_type_ = kEntrance; }
  OverworldEntrance(int x, int y, uint8_t entrance_id, short map_id,
                    uint16_t map_pos, bool hole)
      : map_pos_(map_pos), entrance_id_(entrance_id), is_hole_(hole) {
    x_ = x;
    y_ = y;
    map_id_ = map_id;  // Store original map_id (no corruption)
    entity_id_ = entrance_id;
    entity_type_ = kEntrance;

    // Use normalized map_id for coordinate calculations
    uint8_t normalized_map_id = map_id % 0x40;
    int mapX = normalized_map_id % 8;
    int mapY = normalized_map_id / 8;

    // Use base game_x_/game_y_ instead of duplicated area_x_/area_y_
    game_x_ = static_cast<int>((std::abs(x - (mapX * 512)) / 16));
    game_y_ = static_cast<int>((std::abs(y - (mapY * 512)) / 16));
  }

  void UpdateMapProperties(uint16_t map_id,
                           const void* context = nullptr) override;

  // In expanded ROMs these legacy records describe overlapping, inactive
  // bytes. Keep a load snapshot so Save can reject edits instead of dropping
  // them, even after a previous expanded Save changed those ROM bytes.
  void RememberHoleSourceState(size_t row) {
    hole_source_state_ = HoleState();
    hole_source_row_ = row;
  }
  bool HasUnchangedHoleSourceState(size_t row) const {
    return hole_source_state_ && hole_source_row_ == row &&
           *hole_source_state_ == HoleState();
  }

 private:
  std::array<int, 9> HoleState() const {
    return {map_id_, map_pos_, entrance_id_, x_,     y_,
            game_x_, game_y_,  is_hole_,     deleted};
  }
  std::optional<std::array<int, 9>> hole_source_state_;
  size_t hole_source_row_ = 0;
};
constexpr int kEntranceTileTypePtrLow = 0xDB8BF;
constexpr int kEntranceTileTypePtrHigh = 0xDB917;
constexpr int kNumEntranceTileTypes = 0x2C;

struct OverworldEntranceTileTypes {
  std::array<uint16_t, kNumEntranceTileTypes> low;
  std::array<uint16_t, kNumEntranceTileTypes> high;
};

absl::StatusOr<std::vector<OverworldEntrance>> LoadEntrances(Rom* rom);
// Background readers supply their captured address settings explicitly.
absl::StatusOr<std::vector<OverworldEntrance>> LoadEntrances(
    Rom* rom, const core::RomAddressOverrides& addresses);
absl::StatusOr<std::vector<OverworldEntrance>> LoadHoles(Rom* rom);

absl::Status SaveEntrances(Rom* rom,
                           const std::vector<OverworldEntrance>& entrances,
                           bool expanded_entrances);
absl::Status SaveEntrances(Rom* rom,
                           const std::vector<OverworldEntrance>& entrances,
                           bool expanded_entrances,
                           const core::RomAddressOverrides& addresses);
absl::Status SaveHoles(Rom* rom, const std::vector<OverworldEntrance>& holes);

inline std::optional<size_t> FindFirstAvailableEntranceSlot(
    const std::vector<OverworldEntrance>& entries) {
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].deleted) {
      return i;
    }
  }
  return std::nullopt;
}

inline absl::StatusOr<OverworldEntranceTileTypes> LoadEntranceTileTypes(
    const Rom* rom) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError(
        "ROM must be loaded to read entrance tile types");
  }
  constexpr size_t kTableBytes =
      static_cast<size_t>(kNumEntranceTileTypes) * sizeof(uint16_t);
  if (static_cast<size_t>(kEntranceTileTypePtrLow) + kTableBytes >
          rom->size() ||
      static_cast<size_t>(kEntranceTileTypePtrHigh) + kTableBytes >
          rom->size()) {
    return absl::OutOfRangeError(
        "ROM is too small for ValidDoorTypes entrance tile type tables");
  }

  OverworldEntranceTileTypes tiletypes{};
  for (int i = 0; i < kNumEntranceTileTypes; ++i) {
    ASSIGN_OR_RETURN(auto value_low,
                     rom->ReadWord(kEntranceTileTypePtrLow + (i * 2)));
    tiletypes.low[i] = value_low;
    ASSIGN_OR_RETURN(auto value_high,
                     rom->ReadWord(kEntranceTileTypePtrHigh + (i * 2)));
    tiletypes.high[i] = value_high;
  }
  return tiletypes;
}

inline absl::Status SaveEntranceTileTypes(
    Rom* rom, const OverworldEntranceTileTypes& tiletypes) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError(
        "ROM must be loaded to write entrance tile types");
  }
  constexpr size_t kTableBytes =
      static_cast<size_t>(kNumEntranceTileTypes) * sizeof(uint16_t);
  if (static_cast<size_t>(kEntranceTileTypePtrLow) + kTableBytes >
          rom->size() ||
      static_cast<size_t>(kEntranceTileTypePtrHigh) + kTableBytes >
          rom->size()) {
    return absl::OutOfRangeError(
        "ROM is too small for ValidDoorTypes entrance tile type tables");
  }

  for (int i = 0; i < kNumEntranceTileTypes; ++i) {
    RETURN_IF_ERROR(
        rom->WriteShort(kEntranceTileTypePtrLow + (i * 2), tiletypes.low[i]));
    RETURN_IF_ERROR(
        rom->WriteShort(kEntranceTileTypePtrHigh + (i * 2), tiletypes.high[i]));
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3

#endif
