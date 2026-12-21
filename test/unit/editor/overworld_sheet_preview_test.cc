#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"

#include <vector>

#include "absl/types/span.h"
#include "app/gfx/resource/arena.h"
#include "gtest/gtest.h"
#include "zelda3/overworld/overworld_map.h"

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

TEST(OverworldSheetPreviewTest, AnimationAndBadInputsCannotVoteAcrossSlots) {
  SheetPaletteUsage usage;
  const auto defaults = usage.Resolve();
  const int alternate = (defaults[7] + 1) % 8;
  for (int id : {-1, 448, 479, 512})
    usage.Observe(id, alternate);
  usage.Observe(480, -1);
  usage.Observe(511, 8);
  EXPECT_EQ(usage.Resolve(), defaults);
  usage.Observe(480, alternate);
  usage.Observe(511, alternate);
  auto expected = defaults;
  expected[7] = alternate;
  EXPECT_EQ(usage.Resolve(), expected);
  EXPECT_EQ(usage.counts[7][alternate], 2);
}

TEST(OverworldSheetPreviewTest, PageUsageWinsAndTiesKeepDefault) {
  SheetPaletteUsage usage;
  usage.Observe(0x87, 5);
  usage.Observe(0x87, 5);
  usage.Observe(0x88, 2);
  usage.Observe(0x1c0, 3);
  usage.Observe(512, 1);
  usage.Observe(0x87, -1);
  auto rows = usage.Resolve();
  EXPECT_EQ(rows[2], 5);
  EXPECT_EQ(rows[7], OverworldSlotPreviewRow(7));
  usage.Observe(0, 4);
  usage.Observe(1, 2);
  EXPECT_EQ(usage.Resolve()[0], 2);
  const auto colors = RampPalette(128);
  auto palette = OverworldSlotPreviewPalette(colors, 2, rows[2]);
  ASSERT_EQ(palette.size(), 8);
  EXPECT_EQ(palette[1].snes(), colors[81].snes());
  std::vector<uint8_t> gfx(3 * 4096, 1);
  EXPECT_EQ(BuildRemappedTile8AreaGraphics(gfx, &rows)[8192], 81);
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

TEST(OverworldSheetPreviewTest,
     RemapsTile8AreaGraphicsToSlotPalettesAndPreservesZero) {
  constexpr size_t kSlotBytes = 128 * 32;
  std::vector<uint8_t> current_graphics(16 * kSlotBytes, 0);

  for (int s = 0; s < 8; ++s) {
    const size_t base = static_cast<size_t>(s) * kSlotBytes;
    const bool high_half = zelda3::OverworldMap::SlotUsesHighPaletteHalf(s);
    current_graphics[base + 0] = 0;
    current_graphics[base + 1] = high_half ? 0x88 : 0x00;
    current_graphics[base + 2] = high_half ? static_cast<uint8_t>(0x88 + 3) : 3;
    current_graphics[base + 3] = 5;
    current_graphics[base + 4] = 11;  // 4BPP high-half preview pixel.
  }
  current_graphics[8 * kSlotBytes + 1] = 2;   // Global sprite -> row 9
  current_graphics[12 * kSlotBytes + 1] = 4;  // Area sprite pal 1 -> row 13
  current_graphics[14 * kSlotBytes + 1] = 6;  // Area sprite pal 2 -> row 14

  const auto remapped = BuildRemappedTile8AreaGraphics(current_graphics);
  ASSERT_EQ(remapped.size(), current_graphics.size());

  for (int s = 0; s < 8; ++s) {
    const size_t base = static_cast<size_t>(s) * kSlotBytes;
    const int row = OverworldSlotPreviewRow(s);
    const int half = zelda3::OverworldMap::SlotUsesHighPaletteHalf(s) ? 8 : 0;
    EXPECT_EQ(remapped[base + 0], 0);
    EXPECT_EQ(remapped[base + 1], 0);
    EXPECT_EQ(remapped[base + 2], static_cast<uint8_t>(row * 16 + half + 3));
    EXPECT_EQ(remapped[base + 3], static_cast<uint8_t>(row * 16 + half + 5));
    EXPECT_EQ(remapped[base + 4], static_cast<uint8_t>(row * 16 + 11));
  }
  EXPECT_EQ(remapped[8 * kSlotBytes + 1], static_cast<uint8_t>(9 * 16 + 2));
  EXPECT_EQ(remapped[12 * kSlotBytes + 1], static_cast<uint8_t>(13 * 16 + 4));
  EXPECT_EQ(remapped[14 * kSlotBytes + 1], static_cast<uint8_t>(14 * 16 + 6));
  EXPECT_TRUE(BuildRemappedTile8AreaGraphics({}).empty());
}

TEST(OverworldSheetPreviewTest,
     AreaGraphicsHashChangesWithPixelsPaletteAndRevisions) {
  std::vector<uint8_t> pixels(128 * 32, 1);
  auto palette = RampPalette(256);

  const uint64_t baseline = HashOverworldTile8AreaGraphics(
      pixels, palette, /*sheet_revisions_hash=*/7);

  auto edited_pixels = pixels;
  edited_pixels[17] = 5;
  EXPECT_NE(HashOverworldTile8AreaGraphics(edited_pixels, palette, 7),
            baseline);

  auto edited_palette = palette;
  edited_palette[3 * 16 + 9] = gfx::SnesColor(31, 0, 15);
  EXPECT_NE(HashOverworldTile8AreaGraphics(pixels, edited_palette, 7),
            baseline);

  EXPECT_NE(HashOverworldTile8AreaGraphics(pixels, palette, 8), baseline);
}

}  // namespace
}  // namespace yaze::editor
