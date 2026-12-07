#ifndef YAZE_ROM_EXPANDED_OVERWORLD_OLD_TABLE_AUDIT_H_
#define YAZE_ROM_EXPANDED_OVERWORLD_OLD_TABLE_AUDIT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::rom {

// One map-property family the native game reads through
// %LyraCurrentIndexed / %LyraCurrentSpriteIndexed
// (Oracle Overworld/lyra_native_loaders.asm). Maps in
// [first_map, first_map + map_count) read `old_pc` (the ZScream pool table);
// tail maps read Lyra directory entry `table_id`. yaze renders every map from
// the directory entry, so a row that differs between the two is a map that
// looks one way in yaze and another way in game.
struct LyraDualReadFamily {
  const char* name;
  uint16_t table_id;
  size_t old_pc;
  uint16_t first_map;
  uint16_t map_count;
};

// Ordered as the ASM instances. Stride comes from the directory entry.
inline constexpr std::array<LyraDualReadFamily, 24> kLyraDualReadFamilies = {{
    {"animated", 4, 0x1402A0, 0, 160},
    {"main_palette", 2, 0x140160, 0, 160},
    {"overlay", 5, 0x140340, 0, 160},
    {"size", 30, 0x1788D, 0, 160},
    {"parent", 7, 0x140998, 0, 160},
    {"transition_y", 12, 0x140F38, 0, 160},
    {"transition_x", 13, 0x141078, 0, 160},
    {"scroll_north", 14, 0x1411B8, 0, 160},
    {"scroll_west", 15, 0x1412F8, 0, 160},
    {"palette_set", 31, 0x4C635, 0, 160},
    // Old table covers maps $80-$9F only (ASM bias $80).
    {"special_entry_gfx", 27, 0x16821, 128, 32},
    {"area_gfx", 26, 0x7C9C, 0, 160},
    {"bomb_door", 22, 0x12644, 0, 160},
    {"hidden_items", 23, 0x12784, 0, 160},
    {"sign", 19, 0x1417F8, 0, 160},
    {"gfx", 6, 0x140480, 0, 160},
    {"mosaic", 3, 0x140200, 0, 160},
    {"by_screen1", 8, 0x140A38, 0, 160},
    {"by_screen2", 9, 0x140B78, 0, 160},
    {"by_screen3", 10, 0x140CB8, 0, 160},
    {"by_screen4", 11, 0x140DF8, 0, 160},
    {"sprites0", 16, 0x141438, 0, 160},
    {"sprites1", 17, 0x141578, 0, 160},
    {"sprites2", 18, 0x1416B8, 0, 160},
}};

struct LyraOldTableMismatch {
  const LyraDualReadFamily* family = nullptr;
  uint16_t map_id = 0;
  size_t old_pc = 0;
  size_t current_pc = 0;
  std::vector<uint8_t> old_bytes;
  std::vector<uint8_t> current_bytes;
};

struct LyraOldTableFamilyResult {
  const LyraDualReadFamily* family = nullptr;
  // False when the directory has no entry for the family or the entry is too
  // short for the compared maps; nothing is compared then.
  bool present = false;
  uint16_t stride = 0;
  size_t current_pc = 0;
  int compared = 0;
  int mismatches = 0;
};

struct LyraOldTableAudit {
  uint16_t revision = 0;
  std::vector<LyraOldTableFamilyResult> families;
  std::vector<LyraOldTableMismatch> mismatches;
  int compared_rows = 0;
  int missing_families = 0;
};

// Read-only. `image` is a headerless ROM. Requires a valid native Lyra
// directory (revision 3-5). `map_filter` limits the compare to one map.
absl::StatusOr<LyraOldTableAudit> AuditLyraOldTables(
    const uint8_t* image, size_t size,
    std::optional<uint16_t> map_filter = std::nullopt);

}  // namespace yaze::rom

#endif  // YAZE_ROM_EXPANDED_OVERWORLD_OLD_TABLE_AUDIT_H_
