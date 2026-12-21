#ifndef YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_ALIASES_H_
#define YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_ALIASES_H_

#include <string>

#include "zelda3/overworld/oosv_overlay_table.h"

namespace yaze::zelda3 {

// Physical overworld map stream locations used to detect OOSV entries that
// still alias ordinary map storage instead of owning independent streams.
struct OosvPhysicalMapStreams {
  int map_id = 0;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  int high_bytes = 0;  // 0 means check exact pointer match only.
  int low_bytes = 0;   // 0 means check exact pointer match only.
  bool high_valid = false;
  bool low_valid = false;
};

struct OosvOverlayAlias {
  uint16_t overlay_id = 0;
  int physical_map = 0;
  bool high_aliased = false;
  bool low_aliased = false;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  uint32_t map_high_pc = 0;
  uint32_t map_low_pc = 0;
};

// Detects populated OOSV entries whose high or low stream PC matches or falls
// inside any physical overworld map stream (same-plane or cross-plane). When
// `physical_maps` is empty, reads the vanilla/ZS Map32 pointer tables at
// PC 0x1794D / 0x17B2D for maps $00-$9F.
std::vector<OosvOverlayAlias> DetectOosvPhysicalMapAliases(
    std::span<const uint8_t> rom_bytes, const OosvOverlayHeader& header,
    std::span<const OosvPhysicalMapStreams> physical_maps = {});

bool IsOosvOverlayAliased(uint16_t overlay_id,
                          std::span<const OosvOverlayAlias> aliases);

std::string FormatOosvAliasSummary(std::span<const OosvOverlayAlias> aliases);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OOSV_OVERLAY_ALIASES_H_
