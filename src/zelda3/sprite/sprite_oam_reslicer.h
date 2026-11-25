#ifndef YAZE_ZELDA3_SPRITE_SPRITE_OAM_RESLICER_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_OAM_RESLICER_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace yaze::zelda3 {

enum class OamAnchorMode {
  kBottomCenter = 0,
  kTopLeft = 1,
  kCenter = 2,
};

const char* OamAnchorModeName(OamAnchorMode mode);

struct OamSliceSpec {
  int width_px = 16;   // 8..64 in 8px steps
  int height_px = 24;  // 8..64 in 8px steps
  OamAnchorMode anchor = OamAnchorMode::kBottomCenter;
  uint8_t base_tile = 0x00;  // 0x00..0xFF
  uint8_t palette = 4;       // 0..7
  bool hflip_mirror = false;
  uint8_t priority = 2;  // 0..3 (2 is typical sprite OAM priority)
  bool name_table_page1 = false;
};

struct OamSlicedEntry {
  int dx = 0;
  int dy = 0;
  uint8_t tile = 0;
  uint8_t size = 0x02;  // 0x00 = 8x8, 0x02 = 16x16
  bool hflip = false;
  bool vflip = false;
  uint8_t palette = 4;
  uint8_t priority = 2;
  bool name_table_page1 = false;

  int PixelSize() const { return size == 0x02 ? 16 : 8; }
  uint8_t OamFlagsByte() const;
};

struct OamFootprintPlan {
  OamSliceSpec spec;
  std::vector<OamSlicedEntry> entries;

  int OamSlotCount() const { return static_cast<int>(entries.size()); }
  int Count16x16() const;
  int Count8x8() const;
};

// Snaps `value` to an 8-pixel step within [8, 64].
int NormalizeOamDimensionPx(int value);

// Computes an optimal greedy cover of 16x16 ($02) and 8x8 ($00) OAM entries
// for the footprint defined in `spec`.
OamFootprintPlan BuildOamFootprintPlan(const OamSliceSpec& spec);

// Exports 65816 `Sprite_DrawMultiple` table data (`dw dx, dy : db tile, flags, $00, size`).
std::string ExportOamDrawMultipleAsm(const OamFootprintPlan& plan,
                                     std::string_view label_prefix = "Sprite");

// Exports a JSON manifest snippet describing the footprint and OAM slots.
std::string ExportOamJsonManifest(const OamFootprintPlan& plan);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_OAM_RESLICER_H_
