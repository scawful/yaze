#include "core/catalog_placement.h"

#include <filesystem>
#include <limits>
#include <vector>

#include "cli/handlers/graphics/gfx_sheet_png_commands.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"
#include "zelda3/gfx_sheet_png.h"

namespace yaze::core {
namespace {

struct CatalogPlacementTest : testing::Test {
  std::vector<uint8_t> before = std::vector<uint8_t>(128 * 32, 0);
  editor::CatalogAssetPreview art{16, 8, 3, std::vector<uint8_t>(16 * 8, 0)};
  editor::CatalogArtRect crop{0, 0, 16, 8};
};

TEST_F(CatalogPlacementTest, RetainsSheetAndFindsMirroredCharacter) {
  before[7] = 5;
  art.indexed_pixels[0] = art.indexed_pixels[8] = 5;
  const auto original = before;
  auto plan = PreviewCatalogPlacement(0x48, before, art, crop, 17);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(before, original);
  EXPECT_EQ(plan->copy.before_pixels, original);
  EXPECT_EQ(plan->copy.changed_tiles, (std::vector<int>{17, 18}));
  EXPECT_EQ(plan->changed_pixels, 2);
  EXPECT_EQ(plan->occupied_changes, 0);
  EXPECT_EQ(plan->new_patterns, 0);
  EXPECT_EQ(plan->indices_used, 33);
  ASSERT_EQ(plan->reuse.size(), 2);
  EXPECT_EQ(plan->reuse[0].source, 0);
  EXPECT_TRUE(plan->reuse[0].hflip);
  EXPECT_FALSE(plan->reuse[0].within_crop);
  EXPECT_EQ(plan->copy.after_pixels[8 * 128 + 8], 5);
}

TEST_F(CatalogPlacementTest, DoesNotSuggestACharacterBeingOverwritten) {
  art.indexed_pixels[0] = art.indexed_pixels[15] = 3;
  before[7] = 3;
  const auto plan = PreviewCatalogPlacement(0x48, before, art, crop, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->occupied_changes, 1);
  EXPECT_EQ(plan->new_patterns, 1);
  ASSERT_EQ(plan->reuse.size(), 1);
  EXPECT_TRUE(plan->reuse[0].within_crop);
  EXPECT_TRUE(plan->reuse[0].hflip);
}

TEST_F(CatalogPlacementTest, NoOpAndSubcropRespectLogicalLayout) {
  art.indexed_pixels[8] = 1;
  auto plan = PreviewCatalogPlacement(0x48, before, art, {8, 0, 8, 8}, 63);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->copy.changed_tiles, (std::vector<int>{63}));
  auto again = PreviewCatalogPlacement(0x48, plan->copy.after_pixels, art,
                                       {8, 0, 8, 8}, 63);
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(again->unchanged, 1);
  EXPECT_EQ(again->changed_pixels, 0);
  EXPECT_EQ(again->new_patterns, 0);
}

TEST_F(CatalogPlacementTest, RejectsWrappedBadDepthAndMisalignedCrops) {
  EXPECT_FALSE(PreviewCatalogPlacement(0x48, before, art, crop, 15).ok());
  EXPECT_FALSE(
      PreviewCatalogPlacement(0x48, before, art, {1, 0, 8, 8}, 2).ok());
  EXPECT_FALSE(
      PreviewCatalogPlacement(0x48, before, art,
                              {std::numeric_limits<int>::max(), 0, 8, 8}, 2)
          .ok());
  EXPECT_FALSE(PreviewCatalogPlacement(0xFF, before, art, crop, 2).ok());
  art.bpp = 4;
  EXPECT_FALSE(PreviewCatalogPlacement(0x48, before, art, crop, 2).ok());
  art.bpp = 3;
  art.indexed_pixels[0] = 8;
  EXPECT_FALSE(PreviewCatalogPlacement(0x48, before, art, crop, 2).ok());
}

TEST_F(CatalogPlacementTest, MissingMcgfxIsNotATransparentTile) {
  before[0] = 5;
  editor::CatalogSheetSource source;
  source.is_mcgfx_entry = true;
  source.source_bbox = {0, 0, 8, 8};
  auto missing =
      editor::BuildMcgfxAssetPreview(source, source.source_bbox, "full");
  ASSERT_TRUE(missing.ok()) << missing.status();
  const auto blocked =
      PreviewCatalogPlacement(0x48, before, *missing, source.source_bbox, 0);
  EXPECT_EQ(blocked.status().code(), absl::StatusCode::kFailedPrecondition);

  const auto path = test::UniqueTempPath("transparent_catalog", ".png");
  auto png = util::EncodeRgbaPng(8, 8, std::vector<uint8_t>(8 * 8 * 4, 0));
  ASSERT_TRUE(png.ok()) << png.status();
  ASSERT_TRUE(util::WriteBinaryFile(path.string(), *png).ok());
  source.preview_path = path.string();
  auto decoded =
      editor::BuildMcgfxAssetPreview(source, source.source_bbox, "full");
  std::filesystem::remove(path);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_EQ(decoded->indexed_pixels, missing->indexed_pixels);
  auto plan =
      PreviewCatalogPlacement(0x48, before, *decoded, source.source_bbox, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->occupied_changes, 1);
  EXPECT_EQ(plan->copy.after_pixels[0], 0);
  EXPECT_EQ(before[0], 5);
}

TEST_F(CatalogPlacementTest, WriteFlagNeverAdmitted) {
  cli::GfxCatalogPlaceCommandHandler handler;
  cli::resources::ArgumentParser args({"--catalog=a.json", "--asset=x",
                                       "--sheet=0x48", "--first=0", "--write"});
  EXPECT_FALSE(handler.ValidateArgs(args).ok());
}

TEST_F(CatalogPlacementTest, CompareFindsExistingPairAtBottomRight) {
  before[24 * 128 + 112] = art.indexed_pixels[0] = 5;
  before[24 * 128 + 120] = art.indexed_pixels[8] = 4;
  const auto plan = CompareCatalogPositions(0x48, before, art, crop);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->first, 62);
  EXPECT_EQ(plan->unchanged, 2);
  EXPECT_TRUE(plan->copy.changed_tiles.empty());
  EXPECT_FALSE(CompareCatalogPositions(0x48, before, art, {0, 0, 9, 8}).ok());
}

TEST_F(CatalogPlacementTest, ScaledComparisonPreservesIndicesAndDiff) {
  const auto palette = zelda3::GrayscaleSheetPalette();
  const std::vector<uint8_t> original(1536);
  auto edited = original;
  edited[0] = 0x80;
  const auto png = zelda3::ExportSheetDiffPng(original, edited, palette, 6);
  ASSERT_TRUE(png.ok()) << png.status();
  const auto image = util::DecodePng(*png);
  ASSERT_TRUE(image.ok() && image->indexed);
  ASSERT_EQ(image->width, 768);
  ASSERT_EQ(image->height, 576);
  EXPECT_EQ(image->indices[0], 0);
  EXPECT_EQ(image->indices[192 * 768 + 5], 1);
  EXPECT_EQ(image->indices[384 * 768 + 5], 8);
  EXPECT_EQ(image->indices[384 * 768 + 6], 0);
  EXPECT_FALSE(zelda3::ExportSheetDiffPng(original, edited, palette, 0).ok());
}

}  // namespace
}  // namespace yaze::core
