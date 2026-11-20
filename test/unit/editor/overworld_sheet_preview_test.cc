#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"

#include <vector>

#include "absl/types/span.h"
#include "app/gfx/resource/arena.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

gfx::SnesPalette RampPalette(int count) {
  std::vector<gfx::SnesColor> colors;
  colors.reserve(count);
  for (int i = 0; i < count; ++i) {
    colors.emplace_back(static_cast<uint8_t>(i), static_cast<uint8_t>(255 - i),
                        static_cast<uint8_t>(i / 2));
  }
  return gfx::SnesPalette(colors);
}

TEST(OverworldSheetPreviewTest, SlotUsesTheMapRowAndHalf) {
  const auto palette = RampPalette(128);
  EXPECT_EQ(OverworldSlotPreviewRow(0), 2);
  EXPECT_EQ(OverworldSlotPreviewRow(1), 2);
  EXPECT_EQ(OverworldSlotPreviewRow(5), 5);
  EXPECT_EQ(OverworldSlotPreviewRow(6), 5);
  EXPECT_EQ(OverworldSlotPreviewRow(7), 7);

  const auto slot0 = OverworldSlotPreviewPalette(palette, 0);
  const auto slot1 = OverworldSlotPreviewPalette(palette, 1);
  const auto slot5 = OverworldSlotPreviewPalette(palette, 5);
  ASSERT_EQ(slot0.size(), 8u);
  ASSERT_EQ(slot1.size(), 8u);
  // Slot 0 reads the high half of row 2. Slot 1 reads the low half.
  EXPECT_EQ(slot0[0].snes(), palette[2 * 16 + 8].snes());
  EXPECT_EQ(slot0[7].snes(), palette[2 * 16 + 15].snes());
  EXPECT_EQ(slot1[0].snes(), palette[2 * 16].snes());
  EXPECT_EQ(slot1[7].snes(), palette[2 * 16 + 7].snes());
  EXPECT_EQ(slot5[0].snes(), palette[5 * 16 + 8].snes());
  EXPECT_NE(slot0[1].snes(), slot1[1].snes());
}

TEST(OverworldSheetPreviewTest, KeyChangesWhenSheetOrPaletteChanges) {
  const auto palette = RampPalette(128);
  const auto slot_palette = OverworldSlotPreviewPalette(palette, 2);
  const auto key = MakeOverworldSheetPreviewKey(0x21, 4, slot_palette);
  EXPECT_EQ(MakeOverworldSheetPreviewKey(0x21, 4, slot_palette), key);
  EXPECT_NE(MakeOverworldSheetPreviewKey(0x22, 4, slot_palette), key);
  EXPECT_NE(MakeOverworldSheetPreviewKey(0x21, 5, slot_palette), key);

  auto recolored = palette;
  recolored[2 * 16 + 3] = gfx::SnesColor(31, 0, 0);
  const auto other = OverworldSlotPreviewPalette(recolored, 2);
  EXPECT_NE(other[3].snes(), slot_palette[3].snes());
  EXPECT_NE(MakeOverworldSheetPreviewKey(0x21, 4, other), key);
}

TEST(OverworldSheetPreviewTest, CacheReusesBitmapUntilSheetOrPaletteChanges) {
  OverworldSheetPreviewCache cache;
  std::vector<uint8_t> pixels(128, 1);
  pixels[0] = 4;
  const auto palette = OverworldSlotPreviewPalette(RampPalette(128), 1);
  const auto key = MakeOverworldSheetPreviewKey(9, 1, palette);
  auto* first = cache.Sync(key, pixels, palette);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(cache.size(), 1u);
  EXPECT_EQ(first->vector()[0], 4);
  EXPECT_EQ(first->palette()[1].snes(), palette[1].snes());

  auto* again = cache.Sync(key, pixels, palette);
  EXPECT_EQ(again, first);
  EXPECT_EQ(cache.size(), 1u);

  pixels[0] = 6;
  auto revised = key;
  revised.revision = 2;
  auto* updated = cache.Sync(revised, pixels, palette);
  ASSERT_NE(updated, nullptr);
  EXPECT_EQ(updated->vector()[0], 6);
  EXPECT_EQ(cache.size(), 1u);

  auto recolored = RampPalette(128);
  recolored[2 * 16 + 1] = gfx::SnesColor(0, 31, 0);
  const auto next_palette = OverworldSlotPreviewPalette(recolored, 1);
  const auto next_key = MakeOverworldSheetPreviewKey(9, 2, next_palette);
  auto* recolored_bitmap = cache.Sync(next_key, pixels, next_palette);
  ASSERT_NE(recolored_bitmap, nullptr);
  EXPECT_NE(recolored_bitmap, updated);
  EXPECT_EQ(recolored_bitmap->palette()[1].snes(), next_palette[1].snes());
  EXPECT_EQ(cache.size(), 2u);
  EXPECT_EQ(cache.Sync(next_key, absl::Span<const uint8_t>(), next_palette),
            nullptr);
  gfx::Arena::Get().ClearTextureQueue();
}

}  // namespace
}  // namespace yaze::editor
