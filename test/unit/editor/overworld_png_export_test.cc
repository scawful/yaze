#include "app/editor/overworld/overworld_png_export.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <gtest/gtest.h>

#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "util/image_clipboard.h"
#include "util/indexed_png.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {
namespace {

gfx::SnesPalette MakeTestPalette() {
  std::vector<gfx::SnesColor> colors(256);
  colors[0] = gfx::SnesColor(
      ImVec4(10.0f / 255.0f, 20.0f / 255.0f, 30.0f / 255.0f, 1.0f));
  colors[1] = gfx::SnesColor(
      ImVec4(100.0f / 255.0f, 50.0f / 255.0f, 150.0f / 255.0f, 1.0f));
  colors[2] = gfx::SnesColor(
      ImVec4(200.0f / 255.0f, 100.0f / 255.0f, 50.0f / 255.0f, 1.0f));
  colors[3] = gfx::SnesColor(
      ImVec4(40.0f / 255.0f, 220.0f / 255.0f, 80.0f / 255.0f, 1.0f));
  return gfx::SnesPalette(colors);
}

TEST(OverworldPngExportTest, LayoutPlansMatchWorldAndSeamGeometry) {
  const auto kalyxo =
      BuildOverworldPngLayoutPlan(OverworldPngExportTarget::kKalyxo, 192);
  EXPECT_EQ(kalyxo.width, 4096);
  EXPECT_EQ(kalyxo.height, 4096);
  ASSERT_EQ(kalyxo.placements.size(), 64u);
  EXPECT_EQ(kalyxo.placements.front().map_id, 0x00);
  EXPECT_EQ(kalyxo.placements.front().dst_x, 0);
  EXPECT_EQ(kalyxo.placements.front().dst_y, 0);
  EXPECT_EQ(kalyxo.placements.back().map_id, 0x3F);
  EXPECT_EQ(kalyxo.placements.back().dst_x, 7 * 512);
  EXPECT_EQ(kalyxo.placements.back().dst_y, 7 * 512);

  const auto abyss =
      BuildOverworldPngLayoutPlan(OverworldPngExportTarget::kEonAbyss, 192);
  EXPECT_EQ(abyss.width, 4096);
  EXPECT_EQ(abyss.height, 4096);
  ASSERT_EQ(abyss.placements.size(), 64u);
  EXPECT_EQ(abyss.placements.front().map_id, 0x40);
  EXPECT_EQ(abyss.placements.back().map_id, 0x7F);

  const auto special_v3 = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kSpecialOverworld, 160);
  EXPECT_EQ(special_v3.width, 4096);
  EXPECT_EQ(special_v3.height, 2048);
  ASSERT_EQ(special_v3.placements.size(), 32u);
  EXPECT_EQ(special_v3.placements.front().map_id, 0x80);
  EXPECT_EQ(special_v3.placements.back().map_id, 0x9F);

  const auto special_rev5 = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kSpecialOverworld, 192);
  EXPECT_EQ(special_rev5.width, 4096);
  EXPECT_EQ(special_rev5.height, 4096);
  ASSERT_EQ(special_rev5.placements.size(), 64u);
  EXPECT_EQ(special_rev5.placements.back().map_id, 0xBF);

  const auto stitched = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kStitchedKalyxoSpecial, 192);
  EXPECT_EQ(stitched.width, 8192);
  EXPECT_EQ(stitched.height, 4096);
  ASSERT_EQ(stitched.placements.size(), 128u);

  auto find_placement = [&](int map_id) -> const OverworldPngPlacement* {
    for (const auto& p : stitched.placements) {
      if (p.map_id == map_id) {
        return &p;
      }
    }
    return nullptr;
  };
  // Verify exact cross-world 0 px gutter seam alignment.
  constexpr std::pair<int, int> kSeams[] = {
      {0x1F, 0x98}, {0x27, 0xA0}, {0x2F, 0xA8}, {0x37, 0xB0}, {0x3F, 0xB8}};
  for (const auto& [west, east] : kSeams) {
    const auto* pw = find_placement(west);
    const auto* pe = find_placement(east);
    ASSERT_NE(pw, nullptr) << west;
    ASSERT_NE(pe, nullptr) << east;
    EXPECT_EQ(pw->dst_x + 512, pe->dst_x);
    EXPECT_EQ(pw->dst_y, pe->dst_y);
  }
}

TEST(OverworldPngExportTest, MinishLayoutPacksPopulatedPagesWithoutPadding) {
  const auto empty = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kMinishWorld, 192, {});
  EXPECT_EQ(empty.width, 0);
  EXPECT_EQ(empty.height, 0);
  EXPECT_TRUE(empty.placements.empty());

  const auto one = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kMinishWorld, 192, {0});
  EXPECT_EQ(one.width, 512);
  EXPECT_EQ(one.height, 512);
  ASSERT_EQ(one.placements.size(), 1u);
  EXPECT_EQ(one.placements[0].map_id, zelda3::kMinishFirstArea);

  const auto three = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kMinishWorld, 192, {0, 2, 5});
  EXPECT_EQ(three.width, 1024);
  EXPECT_EQ(three.height, 1024);
  ASSERT_EQ(three.placements.size(), 3u);
  EXPECT_EQ(three.placements[1].dst_x, 512);
  EXPECT_EQ(three.placements[1].dst_y, 0);
  EXPECT_EQ(three.placements[2].dst_x, 0);
  EXPECT_EQ(three.placements[2].dst_y, 512);
  EXPECT_EQ(three.placements[2].map_id, zelda3::kMinishFirstArea + 5);

  const auto single = BuildOverworldPngLayoutPlan(
      OverworldPngExportTarget::kCurrentMinishPage, 192, {}, 3);
  EXPECT_EQ(single.width, 512);
  EXPECT_EQ(single.height, 512);
  ASSERT_EQ(single.placements.size(), 1u);
  EXPECT_EQ(single.placements[0].map_id, zelda3::kMinishFirstArea + 3);
}

TEST(OverworldPngExportTest, SubscreenVisibilityTracksPerScreenOverrides) {
  OverworldSubscreenVisibility vis;
  EXPECT_TRUE(vis.BackgroundEnabledFor(0x18));
  EXPECT_TRUE(vis.ForegroundEnabledFor(0x18));
  EXPECT_FALSE(vis.HasOverride(0x18));

  vis.SetBackgroundFor(0x18, false);
  EXPECT_FALSE(vis.BackgroundEnabledFor(0x18));
  EXPECT_TRUE(vis.ForegroundEnabledFor(0x18));
  EXPECT_TRUE(vis.BackgroundEnabledFor(0x19));
  EXPECT_TRUE(vis.HasOverride(0x18));

  vis.SetForegroundFor(0x80, false);
  EXPECT_FALSE(vis.ForegroundEnabledFor(0x80));
  EXPECT_TRUE(vis.BackgroundEnabledFor(0x80));

  // Clearing background overrides leaves foreground overrides intact.
  vis.ClearBackgroundOverrides();
  EXPECT_TRUE(vis.BackgroundEnabledFor(0x18));
  EXPECT_FALSE(vis.HasOverride(0x18));
  EXPECT_FALSE(vis.ForegroundEnabledFor(0x80));
  EXPECT_TRUE(vis.HasOverride(0x80));

  // Setting back to match the master toggle prunes the entry.
  vis.SetForegroundFor(0x80, true);
  EXPECT_FALSE(vis.HasOverride(0x80));
}

TEST(OverworldPngExportTest, CompositesBgFgAndAdditiveOverlaysAccurately) {
  const gfx::SnesPalette palette = MakeTestPalette();
  constexpr size_t kPixels = 512u * 512u;
  std::vector<uint8_t> terrain(kPixels, 1);
  terrain[0] = 0;  // backdrop pixel

  std::vector<uint8_t> overlay(kPixels, 0);
  overlay[0] = 2;
  overlay[1] = 2;

  std::vector<uint8_t> rgba(kPixels * 4, 0);

  auto px = [&](size_t index) {
    return std::vector<uint8_t>(rgba.begin() + index * 4,
                                rgba.begin() + index * 4 + 4);
  };
  auto pal_rgb = [&](uint8_t idx) {
    const auto rgb = palette[idx].rgb();
    return std::vector<uint8_t>{static_cast<uint8_t>(rgb.x),
                                static_cast<uint8_t>(rgb.y),
                                static_cast<uint8_t>(rgb.z), 255};
  };

  // Background overlay replaces opaque RGB wherever overlay is non-zero.
  CompositeScreenBuffersRgba(terrain, palette, overlay, palette,
                             /*overlay_is_background=*/true, {}, rgba.data(),
                             512, 512, 0, 0);
  EXPECT_EQ(px(0), pal_rgb(2));
  EXPECT_EQ(px(2), pal_rgb(1));

  // Foreground overlay blends 50% with terrain.
  CompositeScreenBuffersRgba(terrain, palette, overlay, palette,
                             /*overlay_is_background=*/false, {}, rgba.data(),
                             512, 512, 0, 0);
  const auto c1 = pal_rgb(1);
  const auto c2 = pal_rgb(2);
  EXPECT_EQ(px(1), (std::vector<uint8_t>{
                       static_cast<uint8_t>((c1[0] + c2[0]) / 2),
                       static_cast<uint8_t>((c1[1] + c2[1]) / 2),
                       static_cast<uint8_t>((c1[2] + c2[2]) / 2), 255}));
  EXPECT_EQ(px(2), c1);

  // Additive light overlay overrides lit pixels only.
  std::vector<uint8_t> additive(kPixels * 4, 0);
  additive[1 * 4 + 0] = 250;
  additive[1 * 4 + 1] = 240;
  additive[1 * 4 + 2] = 230;
  additive[1 * 4 + 3] = 255;
  CompositeScreenBuffersRgba(terrain, palette, {}, palette,
                             /*overlay_is_background=*/false, additive,
                             rgba.data(), 512, 512, 0, 0);
  EXPECT_EQ(px(1), (std::vector<uint8_t>{250, 240, 230, 255}));
  EXPECT_EQ(px(2), c1);
}

TEST(OverworldPngExportTest, RendersMinishPageFromTile16Blockset) {
  const gfx::SnesPalette palette = MakeTestPalette();
  // 8 tiles wide x 1 tile row = 128 x 16 bytes.
  std::vector<uint8_t> blockset(128u * 16u, 0);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      blockset[y * 128 + (16 + x)] = 3;  // tile 1 filled with color 3
    }
  }
  MinishTerrain::Page page;
  page.tiles.fill(0);
  page.tiles[1] = 1;      // (x=1, y=0) -> pixel (16, 0)
  page.tiles[32] = 9999;  // out of range -> backdrop color 0

  std::vector<uint8_t> rgba(512u * 512u * 4, 0);
  ASSERT_TRUE(CompositeMinishPageRgba(blockset, palette, 8, page, rgba.data(),
                                      512, 512, 0, 0)
                  .ok());

  const auto c0 = palette[0].rgb();
  const auto c3 = palette[3].rgb();
  const size_t at_tile1 = static_cast<size_t>(16) * 4;
  EXPECT_EQ(rgba[at_tile1 + 0], static_cast<uint8_t>(c3.x));
  EXPECT_EQ(rgba[at_tile1 + 1], static_cast<uint8_t>(c3.y));
  EXPECT_EQ(rgba[at_tile1 + 2], static_cast<uint8_t>(c3.z));
  EXPECT_EQ(rgba[at_tile1 + 3], 255);

  const size_t at_oob = (static_cast<size_t>(16) * 512) * 4;
  EXPECT_EQ(rgba[at_oob + 0], static_cast<uint8_t>(c0.x));
  EXPECT_EQ(rgba[at_oob + 1], static_cast<uint8_t>(c0.y));
  EXPECT_EQ(rgba[at_oob + 2], static_cast<uint8_t>(c0.z));
  EXPECT_EQ(rgba[at_oob + 3], 255);
}

TEST(OverworldPngExportTest, SavesValidPngFileAndCopiesToPrivatePasteboard) {
  OverworldPngImage image;
  image.width = 4;
  image.height = 4;
  image.rgba.assign(4 * 4 * 4, 255);
  image.rgba[0] = 12;
  image.rgba[1] = 34;
  image.rgba[2] = 56;
  image.rgba[3] = 255;

  const auto dir =
      std::filesystem::temp_directory_path() / "yaze_overworld_png_export_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const auto base_path = dir / "test_export";  // intentionally omits .png
  ASSERT_TRUE(SaveOverworldPngToFile(image, base_path.string()).ok());
  const auto png_path = dir / "test_export.png";
  ASSERT_TRUE(std::filesystem::exists(png_path));

  const auto file_bytes = util::ReadBinaryFile(png_path.string());
  ASSERT_TRUE(file_bytes.ok());
  const auto decoded = util::DecodePng(*file_bytes);
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(decoded->width, 4);
  EXPECT_EQ(decoded->height, 4);
  EXPECT_EQ(decoded->rgba, image.rgba);
  std::filesystem::remove_all(dir);

  if (!util::ImageClipboardSupported()) {
    GTEST_SKIP() << "Image clipboard not supported on this platform";
  }
  const std::string board = "org.yaze.test.overworld-png-export";
  ASSERT_TRUE(CopyOverworldPngToClipboard(image, board).ok());
  const auto back = util::GetClipboardPng(board);
  ASSERT_TRUE(back.ok()) << back.status();
  const auto clip_decoded = util::DecodePng(*back);
  ASSERT_TRUE(clip_decoded.ok());
  EXPECT_EQ(clip_decoded->width, 4);
  EXPECT_EQ(clip_decoded->height, 4);
  EXPECT_EQ(clip_decoded->rgba, image.rgba);
}

}  // namespace
}  // namespace yaze::editor
