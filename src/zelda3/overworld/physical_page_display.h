#ifndef YAZE_ZELDA3_OVERWORLD_PHYSICAL_PAGE_DISPLAY_H_
#define YAZE_ZELDA3_OVERWORLD_PHYSICAL_PAGE_DISPLAY_H_

#include <span>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/graphics_preview.h"

namespace yaze::zelda3 {

inline absl::Status ValidateDisplaySources(
    const AreaGraphicsDisplayOverride::PageRules& rules,
    std::span<const gfx::Tile16> definitions, int page) {
  auto matches = [&](uint16_t id, const std::array<uint16_t, 4>& words) {
    if (id >= definitions.size())
      return false;
    for (int q = 0; q < 4; ++q) {
      if (gfx::TileInfoToWord(definitions[id].tiles_info[q]) != words[q])
        return false;
    }
    return true;
  };
  for (const auto& [id, rule] : rules) {
    if (!matches(id, rule.source_words) ||
        !matches(rule.donor_tile16, rule.donor_source_words)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Physical display source mismatch on page 0x%02X "
                          "Tile16 0x%03X donor 0x%03X",
                          page, id, rule.donor_tile16));
    }
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_PHYSICAL_PAGE_DISPLAY_H_
