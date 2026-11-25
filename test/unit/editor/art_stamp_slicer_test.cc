#include "app/editor/graphics/art_stamp_slicer.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "app/editor/overworld/project_graphics_import.h"
#include "nlohmann/json.hpp"
#include "util/file_util.h"
#include "zelda3/dungeon/custom_object.h"

namespace yaze::editor {
namespace {

ImportedSheetImage MakeMirrorPatternImage() {
  ImportedSheetImage image;
  image.width = 16;
  image.height = 16;
  image.max_index = 3;
  image.palette = {
      {0, 0, 0, 0},
      {24, 24, 24, 255},
      {88, 128, 192, 255},
      {216, 232, 248, 255},
  };
  image.indices.assign(16 * 16, 0);
  // Top-left 8x8 tile has an asymmetric L-shape.
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      uint8_t val = 1;
      if (x == 1 && y >= 1 && y <= 6)
        val = 2;
      if (y == 6 && x >= 1 && x <= 5)
        val = 3;
      image.indices[static_cast<size_t>(y) * 16 + x] = val;
    }
  }
  // Top-right 8x8 tile is the horizontal flip of Top-left.
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      image.indices[static_cast<size_t>(y) * 16 + (8 + x)] =
          image.indices[static_cast<size_t>(y) * 16 + (7 - x)];
    }
  }
  // Bottom-left 8x8 tile is the vertical flip of Top-left.
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      image.indices[static_cast<size_t>(8 + y) * 16 + x] =
          image.indices[static_cast<size_t>(7 - y) * 16 + x];
    }
  }
  // Bottom-right 8x8 tile stays all-zero (empty).
  return image;
}

class ArtStampSlicerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    temp_dir_ =
        std::filesystem::temp_directory_path() /
        ("yaze_art_stamp_slicer_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temp_dir_);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir_, ec);
  }

  std::filesystem::path temp_dir_;
};

TEST_F(ArtStampSlicerTest, DeduplicatesFlipsAndSkipsEmptyTiles) {
  ArtStampSliceOptions opts;
  opts.allow_h_flip = true;
  opts.allow_v_flip = true;
  opts.allow_hv_flip = true;
  opts.skip_empty_tiles = true;
  opts.max_tile_budget = 64;
  opts.bpp = 3;

  auto res = SliceImportedSheet(MakeMirrorPatternImage(), opts);
  ASSERT_TRUE(res.ok()) << res.status();
  EXPECT_EQ(res->tile_width, 2);
  EXPECT_EQ(res->tile_height, 2);
  EXPECT_EQ(res->unique_tile_count, 1);
  EXPECT_EQ(res->duplicates_eliminated, 2);
  EXPECT_EQ(res->empty_tile_count, 1);
  EXPECT_FALSE(res->exceeds_budget);

  ASSERT_EQ(res->placements.size(), 4u);
  EXPECT_FALSE(res->placements[0].h_flip);
  EXPECT_FALSE(res->placements[0].v_flip);
  EXPECT_TRUE(res->placements[1].h_flip);
  EXPECT_FALSE(res->placements[1].v_flip);
  EXPECT_FALSE(res->placements[2].h_flip);
  EXPECT_TRUE(res->placements[2].v_flip);
  EXPECT_TRUE(res->placements[3].is_empty);
}

TEST_F(ArtStampSlicerTest, FlagsOverBudgetAndEncodesCustomObject0x6E) {
  ImportedSheetImage img = MakeMirrorPatternImage();
  // Break symmetry on bottom-right so there are 2 unique tiles without empty.
  img.indices[8 * 16 + 8] = 2;

  ArtStampSliceOptions over_budget;
  over_budget.max_tile_budget = 1;
  over_budget.bpp = 3;
  auto slice = SliceImportedSheet(img, over_budget);
  ASSERT_TRUE(slice.ok()) << slice.status();
  EXPECT_EQ(slice->unique_tile_count, 2);
  EXPECT_TRUE(slice->exceeds_budget);

  ArtStampSliceOptions dun_opts;
  dun_opts.max_tile_budget = 8;
  dun_opts.bpp = 3;
  dun_opts.base_tile_id = 0x180;
  dun_opts.palette_row = 3;
  const auto obj_bin = temp_dir_ / "stamp_obj.bin";
  const auto sheet_bin = temp_dir_ / "stamp_sheet.bin";
  auto exported = ExportDungeonCustomObject(img, obj_bin, sheet_bin, dun_opts);
  ASSERT_TRUE(exported.ok()) << exported.status();
  EXPECT_EQ(exported->unique_tile_count, 2);
  EXPECT_EQ(exported->tile_entry_count, 4);
  EXPECT_EQ(exported->sheet_bytes, 2u * 24u);  // 2 Tile8s @ 3bpp
  EXPECT_TRUE(std::filesystem::exists(exported->palette_pal_path));

  auto raw_obj = util::ReadBinaryFile(obj_bin.string());
  ASSERT_TRUE(raw_obj.ok()) << raw_obj.status();
  auto parsed = zelda3::DecodeCustomObjectBinary(*raw_obj);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->tiles.size(), 4u);
  EXPECT_EQ(parsed->tiles[0].tile_data & 0x03FF, 0x180);
  EXPECT_EQ((parsed->tiles[0].tile_data >> 10) & 0x07, 3);
  EXPECT_NE(parsed->tiles[1].tile_data & 0x4000,
            0);  // H-flipped top-right tile
}

TEST_F(ArtStampSlicerTest, ExportsOverworldProjectPackV2ThatRoundTrips) {
  ImportedSheetImage img = MakeMirrorPatternImage();
  // Put an opaque color in slot 8 to verify transparent-slot 8 remapping.
  img.palette.resize(16, {0, 0, 0, 255});
  img.palette[0] = {0, 0, 0, 0};
  img.palette[8] = {160, 80, 40, 255};
  img.indices[8 * 16 + 8] = 8;
  img.max_index = 8;

  ArtStampSliceOptions opts;
  opts.resource_id = "stone_arch";
  opts.logical_palette_name = "pal_keep";
  opts.max_tile_budget = 64;

  const auto pack_dir = temp_dir_ / "ow_pack";
  auto exported = ExportOverworldProjectPack(img, pack_dir, opts);
  ASSERT_TRUE(exported.ok()) << exported.status();
  EXPECT_EQ(exported->tile16_width, 1);
  EXPECT_EQ(exported->tile16_height, 1);
  EXPECT_TRUE(std::filesystem::exists(exported->catalog_json_path));
  EXPECT_TRUE(std::filesystem::exists(exported->formation_json_path));
  EXPECT_TRUE(std::filesystem::exists(exported->sheet_bin_path));
  EXPECT_TRUE(std::filesystem::exists(exported->palette_pal_path));

  auto loaded =
      LoadProjectGraphicsImport(exported->formation_json_path.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->width, 1);
  EXPECT_EQ(loaded->height, 1);
  ASSERT_EQ(loaded->palettes.size(), 1u);
  EXPECT_EQ(loaded->palettes[0].id, "pal_keep");
  EXPECT_EQ(loaded->cells.size(), 1u);
}

}  // namespace
}  // namespace yaze::editor
