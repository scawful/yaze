#ifndef YAZE_ZELDA3_OVERWORLD_FLY_LOCATIONS_H
#define YAZE_ZELDA3_OVERWORLD_FLY_LOCATIONS_H

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace yaze {

class Rom;

namespace zelda3 {

// Read-only bird / flute destination. x and y are the Link drop-off in
// world pixels (the same space as overworld entrances), not scroll or camera.
enum class FlyLocationSource {
  kVanilla = 0,
  kExpanded = 1,
};

struct FlyLocation {
  int world = 0;      // 0 light, 1 dark, 2 special. Map id / 0x40.
  int pin_index = 0;  // 0..7. Display pin is pin_index + 1 ("Fly 3").
  int map_id = 0;
  int x = 0;
  int y = 0;
  std::string label;
  FlyLocationSource source = FlyLocationSource::kVanilla;
};

// One expanded world's travel tables, addressed by project symbol name.
// areas_symbol is the membership list (map byte + parallel mask byte), not
// eight screen ids. caches_symbol is eight native $32-byte cached-exit
// records; Link's drop-off is word 4 (Y, offset $08) and word 5 (X, offset
// $0A), and word 0 is the destination screen. masks_symbol may be empty.
struct ExpandedFlyTable {
  int map_id_min = 0;
  int map_id_max = 0;  // exclusive
  const char* areas_symbol = "";
  const char* masks_symbol = "";
  const char* caches_symbol = "";
};

// Returns a 24-bit SNES address, matching SymbolProvider::Symbol::address.
// An empty function, or nullopt, means that symbol is not in this ROM.
using FlySymbolLookup =
    std::function<std::optional<uint32_t>(std::string_view name)>;

struct FlyLocationLoadResult {
  std::vector<FlyLocation> locations;
  // True when expanded tables were requested and none of them could be read.
  // Vanilla destinations are still returned.
  bool expanded_unavailable = false;
};

// PC offsets of the vanilla LoadTransport bird rows.
// usdasm bank_02.asm pool LoadTransport:
//   .screen_id    $02EAE5 (first entry "OW 03 - Flute 1"; eight flute words,
//                 then pyramid $5B and the whirlpools — those are not birds)
//   .link_pos_y   $02EB6D
//   .link_pos_x   $02EB8F
// LoROM PC = bank*$8000 + (offset-$8000). The same bytes are
// OWExitMapIdWhirlpool / OWExitYPlayerWhirlpool / OWExitXPlayerWhirlpool.
// Each sibling table is 17 words (0x22 bytes); bird pins use the first 8.
inline constexpr int kVanillaFlyDestinationCount = 8;
inline constexpr uint32_t kFlyTransportScreenIdPc = 0x016AE5;
inline constexpr uint32_t kFlyTransportLinkYPc = 0x016B6D;
inline constexpr uint32_t kFlyTransportLinkXPc = 0x016B8F;
inline constexpr int kLoadTransportTableBytes = 0x22;  // 17 words

// Native cached-exit image consumed by LoadCachedEntranceProperties ($02E5D4).
// $7EC140 screen, $7EC148 Link Y ($20), $7EC14A Link X ($22). Eight records
// are strided by $32.
inline constexpr int kCachedExitRecordBytes = 0x32;
inline constexpr int kExpandedFlyPinCount = 8;
inline constexpr int kCachedExitScreenOffset = 0x00;
inline constexpr int kCachedExitLinkYOffset = 0x08;
inline constexpr int kCachedExitLinkXOffset = 0x0A;

inline int FlyWorldForMap(int map_id) {
  if (map_id < 0 || map_id >= 0xC0) {
    return -1;
  }
  return map_id / 0x40;
}

// Reads the eight vanilla flute drop-offs, then any expanded tables whose
// symbols resolve. Symbol names are supplied by the caller so this parser
// stays a ROM-table reader. When every expanded symbol is missing the result
// is vanilla-only and expanded_unavailable is set.
absl::StatusOr<FlyLocationLoadResult> LoadFlyLocations(
    const Rom& rom, absl::Span<const ExpandedFlyTable> expanded_tables = {},
    const FlySymbolLookup& symbols = {});

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_OVERWORLD_FLY_LOCATIONS_H
