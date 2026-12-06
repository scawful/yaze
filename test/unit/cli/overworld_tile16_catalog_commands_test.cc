#include "cli/handlers/game/overworld_tile16_catalog_commands.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/service/command_registry.h"
#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

namespace yaze::cli::handlers {
namespace {

TEST(OverworldTile16CatalogTest, CommandIsRegisteredAndValidatesArgs) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("overworld-tile16-catalog"));

  OverworldTile16CatalogCommandHandler handler;
  resources::ArgumentParser missing_map({});
  EXPECT_FALSE(handler.ValidateArgs(missing_map).ok());

  resources::ArgumentParser bad_scope({"--map=0xBD", "--scope=bogus"});
  EXPECT_FALSE(handler.ValidateArgs(bad_scope).ok());

  resources::ArgumentParser bad_scale({"--map=0xBD", "--scale=9"});
  EXPECT_FALSE(handler.ValidateArgs(bad_scale).ok());

  resources::ArgumentParser good({"--map=0xBD", "--scope=area", "--scale=2",
                                  "--columns=8", "--collision-bar=on",
                                  "--palette-safe=on"});
  EXPECT_TRUE(handler.ValidateArgs(good).ok());
}

TEST(OverworldTile16CatalogTest, ComputesPrimaryTerrainAndRendersSheet) {
  bool uniform = false;
  std::vector<std::string> tags;
  EXPECT_EQ(ComputePrimaryTerrain(
                {TileTerrainClass::kDeepWater, TileTerrainClass::kDeepWater,
                 TileTerrainClass::kDeepWater, TileTerrainClass::kDeepWater},
                &uniform, &tags),
            "deep_water");
  EXPECT_TRUE(uniform);
  EXPECT_EQ(tags, (std::vector<std::string>{"deep_water"}));

  EXPECT_EQ(ComputePrimaryTerrain(
                {TileTerrainClass::kWalkable, TileTerrainClass::kSolid,
                 TileTerrainClass::kSolid, TileTerrainClass::kSolid},
                &uniform, &tags),
            "mixed");
  EXPECT_FALSE(uniform);
  EXPECT_EQ(tags, (std::vector<std::string>{"walkable", "solid"}));

  std::vector<Tile16CatalogEntry> entries(3);
  entries[0].tile_id = 0x2C3;
  entries[0].graphics_safe = true;
  entries[0].palette_safe = true;
  entries[0].rgba_16x16.assign(16u * 16u * 4u, 0x40);
  entries[1].tile_id = 0xC80;
  entries[1].graphics_safe = true;
  entries[1].palette_safe = true;
  entries[1].tile_type_anomaly = true;
  entries[1].rgba_16x16.assign(16u * 16u * 4u, 0x80);
  entries[2].tile_id = 0xF6B;
  entries[2].graphics_safe = false;
  entries[2].palette_safe = false;
  entries[2].rgba_16x16.assign(16u * 16u * 4u, 0xC0);

  Tile16ContactSheetOptions opts;
  opts.scale = 2;
  opts.columns = 2;
  opts.collision_bar = true;
  opts.title = "TEST SHEET";
  auto rendered = RenderTile16ContactSheet(&entries, opts);
  ASSERT_TRUE(rendered.ok()) << rendered.status();
  EXPECT_GT(rendered->width, 80);
  EXPECT_GT(rendered->height, 100);
  EXPECT_FALSE(rendered->png_bytes.empty());

  auto decoded = ::yaze::util::DecodePng(rendered->png_bytes);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_EQ(decoded->width, rendered->width);
  EXPECT_EQ(decoded->height, rendered->height);

  // Verify cell positions recorded and non-overlapping.
  EXPECT_EQ(entries[0].cell_col, 0);
  EXPECT_EQ(entries[0].cell_row, 0);
  EXPECT_EQ(entries[1].cell_col, 1);
  EXPECT_EQ(entries[1].cell_row, 0);
  EXPECT_EQ(entries[2].cell_col, 0);
  EXPECT_EQ(entries[2].cell_row, 1);
  EXPECT_GT(entries[1].cell_x, entries[0].cell_x);
  EXPECT_GT(entries[2].cell_y, entries[0].cell_y);
}

TEST(OverworldTile16CatalogTest, ExportsJsonAndPngOnFixtureRom) {
  const std::string rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());

  const auto png_out = test::UniqueTempPath("tile16_cat", ".png");
  const auto json_out = test::UniqueTempPath("tile16_cat", ".json");

  OverworldTile16CatalogCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--map=0x00", "--scope=area", "--limit=16", "--scale=2",
                   "--columns=4", "--out-png=" + png_out.string(),
                   "--out-json=" + json_out.string(), "--format=json"},
                  &rom, &output);
  if (status.code() == absl::StatusCode::kUnimplemented) {
    GTEST_SKIP() << status;
  }
  ASSERT_TRUE(status.ok()) << status << "\n" << output;

  const auto parsed = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(parsed.is_discarded()) << output;
  const auto& body = parsed.contains("Overworld Tile16 Visual Catalog")
                         ? parsed["Overworld Tile16 Visual Catalog"]
                         : parsed;
  EXPECT_GT(body["returned_count"].get<int>(), 0);
  EXPECT_LE(body["returned_count"].get<int>(), 16);
  EXPECT_TRUE(std::filesystem::exists(png_out));
  EXPECT_TRUE(std::filesystem::exists(json_out));

  std::error_code ec;
  std::filesystem::remove(png_out, ec);
  std::filesystem::remove(json_out, ec);
}

}  // namespace
}  // namespace yaze::cli::handlers
