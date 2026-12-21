#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_OVERWORLD_SHEET_PREVIEW_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_OVERWORLD_SHEET_PREVIEW_H_

#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

#include "absl/types/span.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_palette.h"

namespace yaze::zelda3 {
class Overworld;
class OverworldMap;
struct GameData;
}  // namespace yaze::zelda3

namespace yaze::editor {

// Identity of a cached overworld sheet thumbnail. The bitmap is reused while
// the sheet id, its pixel revision, and the 8-color slot palette stay the same.
struct OverworldSheetPreviewKey {
  uint16_t sheet_id = 0;
  uint64_t revision = 0;
  uint64_t palette_hash = 0;

  bool operator==(const OverworldSheetPreviewKey&) const = default;
};

// CGRAM row the overworld uses as the default colors for a blockset slot.
int OverworldSlotPreviewRow(int slot);

using SheetPaletteRows = std::array<int, 8>;
struct SheetPaletteUsage {
  std::array<std::array<int, 8>, 8> counts{};
  void Observe(int tile8, int palette);
  SheetPaletteRows Resolve() const;
};
SheetPaletteRows OverworldPagePaletteRows(zelda3::Overworld& ow, int page);

// Eight colors from the map's resolved palette: the low or high half of the
// slot's CGRAM row. Slots 0, 3, 4, and 5 use the high half.
gfx::SnesPalette OverworldSlotPreviewPalette(
    const gfx::SnesPalette& map_palette, int slot, int row = -1);

uint64_t HashOverworldPreviewPalette(const gfx::SnesPalette& palette);

OverworldSheetPreviewKey MakeOverworldSheetPreviewKey(
    uint16_t sheet_id, uint64_t revision, const gfx::SnesPalette& slot_palette);

// Remap stacked 128x32 overworld area graphics slots into 8bpp CGRAM palette
// indices matching each slot's OverworldSlotPreviewRow and high/low half.
// Index 0 (and pre-encoded high-half 0x88) stays 0 (transparent/row-0 bg).
std::vector<uint8_t> BuildRemappedTile8AreaGraphics(
    absl::Span<const uint8_t> current_graphics,
    const SheetPaletteRows* rows = nullptr);

// Hash pixel bytes, resolved map palette colors, and source sheet revisions
// so edits to sheets or Area/Main/Sprite palettes refresh the Tile8 Grid.
uint64_t HashOverworldTile8AreaGraphics(absl::Span<const uint8_t> pixels,
                                        const gfx::SnesPalette& palette,
                                        uint64_t sheet_revisions_hash = 0);

// Hash resolved sheet IDs and current sheet_store revisions for a map.
uint64_t ComputeOverworldMapSheetRevisionsHash(
    const zelda3::OverworldMap& map, const zelda3::GameData* game_data);

// One thumbnail per (sheet, palette). A new sheet revision replaces pixels in
// place; a new palette is a different entry. The arena sheet palettes are not
// modified.
class OverworldSheetPreviewCache {
 public:
  gfx::Bitmap* Sync(const OverworldSheetPreviewKey& key,
                    absl::Span<const uint8_t> pixels,
                    const gfx::SnesPalette& palette);
  void Clear();
  size_t size() const { return entries_.size(); }

 private:
  struct Entry {
    OverworldSheetPreviewKey key;
    gfx::Bitmap bitmap;
  };
  // deque keeps Bitmap addresses stable when a new palette is cached. ImGui
  // holds those pointers until the end of the frame.
  std::deque<Entry> entries_;
  std::unordered_map<uint64_t, size_t> index_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_OVERWORLD_SHEET_PREVIEW_H_
