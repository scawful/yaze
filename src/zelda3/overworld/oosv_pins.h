#pragma once
#include "zelda3/overworld/oosv_overlay_table.h"
namespace yaze::zelda3 {
// Re-read after painting or duplicating an overlay in the same session.
inline absl::StatusOr<std::vector<uint16_t>> OosvPins(const Rom& rom) {
  auto h = InspectOosvHeader(rom);
  if (!h.ok())
    return h.status();
  std::vector<uint16_t> pins;
  if (*h && (**h).relocated_active()) {
    for (const auto& e : (**h).entries) {
      if (!e.populated)
        continue;
      auto ids = DecodeOosvOverlayTile32(rom, e);
      if (!ids.ok())
        return ids.status();
      pins.insert(pins.end(), ids->begin(), ids->end());
    }
  }
  return pins;
}
}  // namespace yaze::zelda3
