#include "zelda3/graphics/project_graphics_asset_catalog.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "gtest/gtest.h"

namespace yaze::zelda3 {
namespace {

TEST(ProjectGraphicsAssetCatalogTest, Decodes2bpp3bppAnd4bppPlanarTiles) {
  // 2bpp: 16 bytes for one 8x8 tile.
  // Row 0: bp0=0xAA (10101010), bp1=0xCC (11001100)
  // Pixels (MSB->LSB): 3, 2, 1, 0, 3, 2, 1, 0.
  std::vector<uint8_t> tile2(16, 0);
  tile2[0] = 0xAA;
  tile2[1] = 0xCC;
  auto dec2 = DecodePlanarSnesGraphics(tile2, 2);
  ASSERT_TRUE(dec2.ok()) << dec2.status().message();
  EXPECT_EQ(dec2->width, 8);
  EXPECT_EQ(dec2->height, 8);
  EXPECT_EQ(dec2->tile_count, 1);
  EXPECT_EQ(dec2->pixels[0], 3);
  EXPECT_EQ(dec2->pixels[1], 2);
  EXPECT_EQ(dec2->pixels[2], 1);
  EXPECT_EQ(dec2->pixels[3], 0);

  // 3bpp: 24 bytes for one 8x8 tile.
  // Row 0: bp0=0x80, bp1=0x40, bp2=0xC0 -> pixel 0 = 5 (bp0|bp2), pixel 1 = 6
  // (bp1|bp2), pixel 2 = 0.
  std::vector<uint8_t> tile3(24, 0);
  tile3[0] = 0x80;
  tile3[1] = 0x40;
  tile3[16] = 0xC0;
  auto dec3 = DecodePlanarSnesGraphics(tile3, 3);
  ASSERT_TRUE(dec3.ok()) << dec3.status().message();
  EXPECT_EQ(dec3->pixels[0], 5);
  EXPECT_EQ(dec3->pixels[1], 6);
  EXPECT_EQ(dec3->pixels[2], 0);

  // 4bpp: 32 bytes for one 8x8 tile.
  // Row 0: bp0=0x80, bp1=0x80, bp2=0x80, bp3=0x80 -> pixel 0 = 15 (0x0F).
  // Row 1: bp3=0x80 -> pixel (0, 1) = 8.
  std::vector<uint8_t> tile4(32, 0);
  tile4[0] = 0x80;
  tile4[1] = 0x80;
  tile4[16] = 0x80;
  tile4[17] = 0x80;
  tile4[19] = 0x80;  // row 1 bp3
  auto dec4 = DecodePlanarSnesGraphics(tile4, 4);
  ASSERT_TRUE(dec4.ok()) << dec4.status().message();
  EXPECT_EQ(dec4->pixels[0], 15);
  EXPECT_EQ(dec4->pixels[1], 0);
  EXPECT_EQ(dec4->pixels[8], 8);

  // Multi-tile grid layout: 3 tiles at 2 tiles/row -> 16x16.
  std::vector<uint8_t> three_tiles(96, 0);
  auto dec_grid = DecodePlanarSnesGraphics(three_tiles, 4, /*tiles_per_row=*/2);
  ASSERT_TRUE(dec_grid.ok());
  EXPECT_EQ(dec_grid->width, 16);
  EXPECT_EQ(dec_grid->height, 16);
  EXPECT_EQ(dec_grid->tile_count, 3);

  // Invalid inputs are rejected cleanly.
  EXPECT_FALSE(DecodePlanarSnesGraphics(tile4, 5).ok());
  std::vector<uint8_t> too_small(8, 0);
  EXPECT_FALSE(DecodePlanarSnesGraphics(too_small, 4).ok());
}

TEST(ProjectGraphicsAssetCatalogTest, ParsesSheetManifestAndExpandedSlots) {
  const std::string json = R"json({
    "schema_version": 2,
    "encoding": "lz2",
    "sheets": [
      { "global_sheet": "0xDF", "source": "expanded_snow.txt", "why": "Expanded slot" },
      { "global_sheet": "0x1C", "source": "dungeon_trim.txt" },
      { "sprite_sheet": "0x64", "source": "npc.png" }
    ],
    "patches": [
      { "name": "trim_a", "sheet": "0x1C" },
      { "name": "extra_slot", "sheet": "0xE0" }
    ]
  })json";

  ProjectGraphicsAsset asset;
  ASSERT_TRUE(ParseSheetManifestSummary(json, &asset).ok());
  EXPECT_EQ(asset.manifest_encoding, "lz2");
  EXPECT_EQ(asset.manifest_patch_count, 2);
  EXPECT_EQ(asset.manifest_expanded_sheet_count, 2);  // 0xDF and 0xE0
  ASSERT_EQ(asset.manifest_entries.size(), 3u);
  EXPECT_TRUE(asset.manifest_entries[0].is_expanded_slot);
  EXPECT_FALSE(asset.manifest_entries[1].is_expanded_slot);
  EXPECT_TRUE(asset.manifest_entries[2].is_sprite_sheet);
  EXPECT_NE(asset.manifest_summary.find("expanded"), std::string::npos);
}

TEST(ProjectGraphicsAssetCatalogTest, DiscoversProjectGraphicsAssets) {
  const auto root =
      std::filesystem::temp_directory_path() / "yaze_test_gfx_asset_catalog";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "Data" / "graphics" / "items", ec);

  {
    std::ofstream f(root / "Data" / "graphics" / "items" / "shield.4bpp",
                    std::ios::binary);
    std::vector<uint8_t> bytes(128, 0);  // 4 tiles
    f.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  }
  {
    std::ofstream f(root / "Data" / "graphics" / "tiles.3bpp",
                    std::ios::binary);
    std::vector<uint8_t> bytes(48, 0);  // 2 tiles
    f.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  }
  {
    std::ofstream f(root / "Data" / "graphics" / "expanded_sheets.json");
    f << R"({"sheets":[{"global_sheet":"0xDF"}]})";
  }

  std::filesystem::create_directories(root / "Menu" / "gfx", ec);
  {
    std::ofstream f(root / "Menu" / "gfx" / "action_icons.2bpp",
                    std::ios::binary);
    const std::string bytes(928, 0);
    f.write(bytes.data(), bytes.size());
  }
  const auto found = DiscoverProjectGraphicsAssets(root);
  std::filesystem::remove_all(root, ec);

  ASSERT_EQ(found.size(), 4u);
  EXPECT_EQ(found[0].format, ProjectGraphicsAssetFormat::kRaw4bpp);
  EXPECT_EQ(found[0].tile_count, 4);
  EXPECT_EQ(found[1].format, ProjectGraphicsAssetFormat::kRaw3bpp);
  EXPECT_EQ(found[1].tile_count, 2);
  EXPECT_EQ(found[2].format, ProjectGraphicsAssetFormat::kRaw2bpp);
  EXPECT_EQ(found[2].tile_count, 58);
  EXPECT_EQ(found[3].format, ProjectGraphicsAssetFormat::kSheetManifestJson);
  EXPECT_EQ(found[3].manifest_expanded_sheet_count, 1);
}

TEST(ProjectGraphicsAssetCatalogTest,
     DiscoversMasksItemsCoreGeneratedDirsAboveOldCap) {
  const auto root =
      std::filesystem::temp_directory_path() / "yaze_test_gfx_dirs_cap";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "Masks" / "gfx", ec);
  std::filesystem::create_directories(root / "Items" / "gfx", ec);
  std::filesystem::create_directories(root / "Core" / "Generated", ec);

  auto write_bin = [](const std::filesystem::path& p, size_t n) {
    std::ofstream f(p, std::ios::binary);
    const std::string bytes(n, '\0');
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  };
  write_bin(root / "Masks" / "gfx" / "mask_sheet.4bpp", 128);
  write_bin(root / "Items" / "gfx" / "item_sheet.3bpp", 48);
  for (int i = 0; i < 600; ++i) {
    write_bin(
        root / "Core" / "Generated" / ("gen_" + std::to_string(i) + ".2bpp"),
        16);
  }

  const auto found = DiscoverProjectGraphicsAssets(root);
  std::filesystem::remove_all(root, ec);

  EXPECT_EQ(found.size(), 602u);
}

}  // namespace
}  // namespace yaze::zelda3
