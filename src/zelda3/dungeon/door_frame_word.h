#pragma once

#include <cstdint>

namespace yaze::zelda3 {

// DFR1 frame words interpreted by Oracle's EstateDoor_Stamp.
inline constexpr uint16_t kDoorFrameKeepTile = 0xFFFE;
inline constexpr uint16_t kDoorFrameSampleFloor = 0xFFFF;

constexpr bool IsDoorFrameTerrainWord(uint16_t word) {
  return word == kDoorFrameKeepTile || word == kDoorFrameSampleFloor;
}

}  // namespace yaze::zelda3
