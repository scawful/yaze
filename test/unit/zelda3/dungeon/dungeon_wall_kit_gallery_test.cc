#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "app/gfx/types/snes_palette.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {

TEST(DungeonWallKitGalleryTest, ParsesSlotLabels) {
  EXPECT_EQ(ParseWallKitPageSlot("Slot 0"), 0);
  EXPECT_EQ(ParseWallKitPageSlot("slot5 walls"), 5);
  EXPECT_EQ(ParseWallKitPageSlot("  SLOT 3"), 3);
  EXPECT_FALSE(ParseWallKitPageSlot("Slot 8").has_value());
  EXPECT_FALSE(ParseWallKitPageSlot("Slot 12").has_value());
  EXPECT_FALSE(ParseWallKitPageSlot("Doors").has_value());
  EXPECT_FALSE(ParseWallKitPageSlot("").has_value());
}

TEST(DungeonWallKitGalleryTest, ParsesPaletteRowFromFileName) {
  EXPECT_EQ(ParseWallKitPaletteRow("walls_row5.pal"), 5);
  EXPECT_EQ(ParseWallKitPaletteRow("doors_ROW2.pal"), 2);
  EXPECT_EQ(ParseWallKitPaletteRow("arrow_row7.pal"), 7);  // "arrow" skipped
  EXPECT_FALSE(ParseWallKitPaletteRow("walls_row12.pal").has_value());
  EXPECT_FALSE(ParseWallKitPaletteRow("walls.pal").has_value());
}

TEST(DungeonWallKitGalleryTest, PixelsBecomeThreeBitRoomSheet) {
  std::vector<uint8_t> pixels = {0x0F, 0x09, 0x07, 0x01};
  auto sheet = WallKitPixelsToRoomSheet(pixels);
  ASSERT_EQ(sheet.size(), kWallKitRoomSheetBytes);
  EXPECT_EQ(sheet[0], 7);
  EXPECT_EQ(sheet[1], 1);
  EXPECT_EQ(sheet[2], 7);
  EXPECT_EQ(sheet[3], 1);
  EXPECT_EQ(sheet[4], 0);

  std::vector<uint8_t> big(kWallKitRoomSheetBytes + 100, 3);
  EXPECT_EQ(WallKitPixelsToRoomSheet(big).size(), kWallKitRoomSheetBytes);
}

TEST(DungeonWallKitGalleryTest, PatchMapsToCgramHalfRow) {
  WallKitPaletteRowPatch patch;
  patch.row = 5;
  patch.half_offset = 8;
  for (int i = 0; i < 8; ++i) {
    patch.colors[i] = static_cast<uint16_t>(0x8000 | (i + 1));
  }
  std::vector<WallKitPaletteRowPatch> patches = {patch};
  auto cgram = WallKitPaletteRowPatchesToCgram(patches);
  ASSERT_EQ(cgram.size(), 7u);  // colour 0 is transparent and skipped
  EXPECT_FALSE(cgram.contains(5 * 16 + 8));
  EXPECT_EQ(cgram.at(5 * 16 + 9), 2);  // high bit masked off
  EXPECT_EQ(cgram.at(5 * 16 + 15), 8);

  patch.row = 1;  // outside BG rows 2-7
  patches = {patch};
  EXPECT_TRUE(WallKitPaletteRowPatchesToCgram(patches).empty());
}

TEST(DungeonWallKitGalleryTest, BuildPreviewTargetsRoomBlocksAndVariant) {
  std::array<uint8_t, 16> blocks{};
  blocks[0] = 0x71;
  blocks[5] = 0x80;

  WallKitPageSheet walls;
  walls.slot = 0;
  walls.pixels.assign(4096, 2);
  walls.palette_row = 5;
  walls.has_palette = true;
  walls.primary_palette = true;
  walls.palette_name = "walls_row5.pal";
  walls.palette[1] = 0x1111;

  WallKitPageSheet doors;
  doors.slot = 5;
  doors.pixels.assign(4096, 4);
  doors.palette_row = 2;
  doors.has_palette = true;
  doors.primary_palette = false;
  doors.palette_name = "doors_row2.pal";
  doors.palette[1] = 0x2222;

  WallKitPageSheet unlabeled;  // slot -1
  std::vector<WallKitPageSheet> pages = {walls, doors, unlabeled};
  auto half = [](int slot) {
    return slot <= 3 ? 8 : 0;
  };

  auto preview = BuildWallKitRoomPreview(pages, blocks, half);
  ASSERT_EQ(preview.sheet_overrides.size(), 2u);
  EXPECT_EQ(preview.sheet_overrides.at(0x71)[0], 2);
  EXPECT_EQ(preview.sheet_overrides.at(0x80)[0], 4);
  ASSERT_EQ(preview.patches.size(), 2u);
  EXPECT_EQ(preview.palette_overrides.at(5 * 16 + 8 + 1), 0x1111);
  EXPECT_EQ(preview.palette_overrides.at(2 * 16 + 0 + 1), 0x2222);
  EXPECT_EQ(preview.notes.size(), 1u);

  std::array<uint16_t, 16> variant{};
  variant[1] = 0x3333;
  preview = BuildWallKitRoomPreview(pages, blocks, half, variant, "alt.pal");
  EXPECT_EQ(preview.palette_overrides.at(5 * 16 + 9), 0x3333);
  EXPECT_EQ(preview.palette_overrides.at(2 * 16 + 1), 0x2222);  // door kept
  EXPECT_EQ(preview.patches.front().source, "alt.pal");
}

TEST(DungeonWallKitGalleryTest, ParsesRemapSheetFromPageLabel) {
  EXPECT_EQ(ParseWallKitPageRemapSheet("Slot 3 ($0B remap): wall cells"), 0x0B);
  EXPECT_EQ(ParseWallKitPageRemapSheet("slot 1 ($03 REMAP)"), 0x03);
  EXPECT_EQ(ParseWallKitPageRemapSheet("Slot 5 ($29 remap): doors"), 0x29);
  EXPECT_FALSE(ParseWallKitPageRemapSheet("Slot 3 walls").has_value());
  EXPECT_FALSE(ParseWallKitPageRemapSheet("Slot 3 ($123 remap)").has_value());
  EXPECT_FALSE(ParseWallKitPageRemapSheet("Slot 3 ($G1 remap)").has_value());
}

TEST(DungeonWallKitGalleryTest, BuildPreviewNotesRemapSheetMismatch) {
  std::array<uint8_t, 16> blocks{};
  blocks[2] = 0x12;
  blocks[3] = 0x09;

  WallKitPageSheet matching;
  matching.slot = 2;
  matching.remap_sheet = 0x12;
  matching.pixels.assign(4096, 1);
  WallKitPageSheet mismatched;
  mismatched.slot = 3;
  mismatched.remap_sheet = 0x0B;
  mismatched.pixels.assign(4096, 1);
  std::vector<WallKitPageSheet> pages = {matching, mismatched};

  auto preview = BuildWallKitRoomPreview(pages, blocks, nullptr);
  EXPECT_EQ(preview.sheet_overrides.size(), 2u);  // pixels still applied
  ASSERT_EQ(preview.notes.size(), 1u);
  EXPECT_NE(preview.notes[0].find("$0B"), std::string::npos);
  EXPECT_NE(preview.notes[0].find("$09"), std::string::npos);
}

constexpr char kWallProfiles[] = R"({
  "profiles": [
    {"id": 1, "name": "d6_goron_timber", "words": "goron.words.json",
     "kit": "goron_timber"},
    {"id": 2, "name": "shrine_power_redrock", "words": "redrock.words.json",
     "kit": "shrine_power_redrock"}
  ],
  "groups": [
    {"name": "d6_goron_f1", "kind": "dungeon", "profile": "d6_goron_timber",
     "rooms": ["098", "078", "098"]},
    {"name": "d6_goron_b1", "kind": "dungeon", "profile": "d6_goron_timber",
     "rooms": ["0A8"]}
  ]
})";

TEST(DungeonWallKitGalleryTest, FindsUsageByKitIdAndSuffix) {
  auto manifest = DungeonStyleManifest::Parse(kWallProfiles);
  ASSERT_TRUE(manifest.ok()) << manifest.status();

  auto usage = FindWallKitUsage("mc_goron_timber", *manifest);
  ASSERT_TRUE(usage.profile.has_value());
  EXPECT_EQ(usage.profile->name, "d6_goron_timber");
  EXPECT_EQ(usage.groups,
            (std::vector<std::string>{"d6_goron_f1", "d6_goron_b1"}));
  EXPECT_EQ(usage.rooms, (std::vector<int>{0x078, 0x098, 0x0A8}));
  EXPECT_EQ(FormatWallKitUsage(usage),
            "rooms $078 $098 $0A8 · groups d6_goron_f1, d6_goron_b1");
  EXPECT_EQ(FormatWallKitUsage(usage, 1),
            "rooms $078 (+2) · groups d6_goron_f1, d6_goron_b1");

  auto exact = FindWallKitUsage("shrine_power_redrock", *manifest);
  ASSERT_TRUE(exact.profile.has_value());
  EXPECT_FALSE(exact.used());
  EXPECT_EQ(FormatWallKitUsage(exact), "not used by any room");

  auto none = FindWallKitUsage("lava_cave", *manifest);
  EXPECT_FALSE(none.profile.has_value());
  EXPECT_EQ(FormatWallKitUsage(none), "not used by any room");
}

TEST(DungeonWallKitGalleryTest, RoomAppliesPaletteOverridesToDungeonRows) {
  gfx::SnesPalette palette(std::vector<uint16_t>(90, 0x0000));
  std::map<uint8_t, uint16_t> overrides = {
      {2 * 16 + 1, 0x0101},   // row 2 col 1 -> index 0
      {5 * 16 + 9, 0x0505},   // row 5 col 9 -> (3*15)+8 = 53
      {7 * 16 + 15, 0x0707},  // row 7 col 15 -> 89
      {5 * 16 + 0, 0x7FFF},   // colour 0: ignored
      {1 * 16 + 3, 0x7FFF},   // row 1: ignored
  };
  Room::ApplyBackgroundPaletteOverrides(overrides, &palette);
  EXPECT_EQ(palette[0].snes(), 0x0101);
  EXPECT_EQ(palette[53].snes(), 0x0505);
  EXPECT_EQ(palette[89].snes(), 0x0707);
  int changed = 0;
  for (size_t i = 0; i < palette.size(); ++i) {
    changed += palette[i].snes() != 0 ? 1 : 0;
  }
  EXPECT_EQ(changed, 3);
  Room::ApplyBackgroundPaletteOverrides(overrides, nullptr);  // no crash
}

TEST(DungeonWallKitGalleryTest, FindsObjectsTheOverlayChanges) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000)).ok());
  // Object 1 reads its tiles from $1E3A (same layout as the tile-pattern test).
  ASSERT_TRUE(rom.WriteShort(0x8002, 0x02E8).ok());
  ASSERT_TRUE(rom.WriteShort(0x1E3A, 0x0890).ok());
  const auto patterns = ParseDungeonTilePatterns("org $009E3A\ndw $4890");
  ASSERT_TRUE(patterns.ok()) << patterns.status();

  const std::vector<int> ids = {1, 1, 0x60};
  EXPECT_EQ(FindTilePatternChangedObjects(&rom, *patterns, ids),
            std::vector<int>{1});

  DungeonTilePatterns empty;
  EXPECT_TRUE(FindTilePatternChangedObjects(&rom, empty, ids).empty());
  EXPECT_TRUE(FindTilePatternChangedObjects(nullptr, *patterns, ids).empty());
}

TEST(DungeonWallKitGalleryTest,
     ApplyAndClearWallKitPreviewToRoomSetsAndRestoresCustomProfile) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  GameData gd;
  gd.graphics_buffer.assign(223 * 4096, 0);
  gd.main_blockset_ids[0] = {0x71, 0x72, 0x73, 0x74, 0x75, 0x80, 0x76, 0x77};

  Room room(0x00C, &rom);
  room.SetGameData(&gd);
  room.LoadRoomGraphics(0);

  WallKitPageSheet walls;
  walls.slot = 0;
  walls.pixels.assign(4096, 2);
  walls.palette_row = 5;
  walls.has_palette = true;
  walls.primary_palette = true;
  walls.palette[1] = 0x1111;

  WallKitPageSheet doors;
  doors.slot = 5;
  doors.pixels.assign(4096, 4);
  doors.palette_row = 2;
  doors.has_palette = true;
  doors.palette[1] = 0x2222;
  std::vector<WallKitPageSheet> pages = {walls, doors};

  WallKitRoomProfile prior_custom;
  prior_custom.profile_id = 7;
  prior_custom.sync_style = 0x81;
  prior_custom.class_words[0x001] = {0x1111};

  std::optional<WallKitRoomProfile> try_profile = WallKitRoomProfile{};
  try_profile->profile_id = 3;
  try_profile->sync_style = 0x83;
  try_profile->class_words[0x001] = {0x2222};

  WallKitRoomPreviewRequest request;
  request.pages = pages;
  request.profile = &try_profile;
  request.render = false;

  const auto res = ApplyWallKitPreviewToRoom(room, request);
  EXPECT_TRUE(res.applied_words);
  EXPECT_EQ(room.wall_kit_preview_mode(),
            Room::WallKitPreviewMode::kCustomProfile);
  ASSERT_TRUE(room.compiled_wall_profile().has_value());
  EXPECT_EQ(room.compiled_wall_profile()->sync_style, 0x83);
  EXPECT_EQ(room.compiled_wall_profile()->class_words.at(0x001),
            (std::vector<uint16_t>{0x2222}));
  // Underworld main blockset 0 maps destination slot 0 to runtime slot 7 (right
  // palette half, +8) and destination slot 5 to runtime slot 2 (left half, +0).
  EXPECT_EQ(room.background_palette_overrides().count(5 * 16 + 1), 0u);
  ASSERT_EQ(room.background_palette_overrides().count(5 * 16 + 8 + 1), 1u);
  EXPECT_EQ(room.background_palette_overrides().at(5 * 16 + 8 + 1), 0x1111);
  ASSERT_EQ(room.background_palette_overrides().count(2 * 16 + 1), 1u);
  EXPECT_EQ(room.background_palette_overrides().at(2 * 16 + 1), 0x2222);

  // Clearing while restoring a prior kCustomProfile puts prior custom back.
  ClearWallKitPreviewFromRoom(
      room, static_cast<uint8_t>(Room::WallKitPreviewMode::kCustomProfile), 7,
      prior_custom, /*render=*/false);
  EXPECT_EQ(room.wall_kit_preview_mode(),
            Room::WallKitPreviewMode::kCustomProfile);
  ASSERT_TRUE(room.compiled_wall_profile().has_value());
  EXPECT_EQ(room.compiled_wall_profile()->sync_style, 0x81);
  EXPECT_TRUE(room.background_palette_overrides().empty());

  // Clearing back to kAuto leaves preview off cleanly.
  ClearWallKitPreviewFromRoom(
      room, static_cast<uint8_t>(Room::WallKitPreviewMode::kAuto), 0,
      std::nullopt, /*render=*/false);
  EXPECT_EQ(room.wall_kit_preview_mode(), Room::WallKitPreviewMode::kAuto);
  EXPECT_TRUE(room.background_palette_overrides().empty());
}

}  // namespace
}  // namespace yaze::zelda3
