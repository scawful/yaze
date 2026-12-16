#include "cli/handlers/game/overworld_tile16_catalog_commands.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "cli/handlers/game/dungeon_action_review.h"
#include "cli/handlers/game/dungeon_render_commands.h"
#include "cli/handlers/game/overworld_render_commands.h"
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

TEST(OverworldTile16CatalogTest, DisplaysUnmappedTilesWithoutClipping) {
  for (int scale : {1, 4}) {
    std::vector<Tile16CatalogEntry> entries(1);
    entries.front().tile_id = 0x850;
    Tile16ContactSheetOptions opts;
    opts.scale = scale;
    opts.title = "MAP BA  1 TILE";
    auto rendered = RenderTile16ContactSheet(&entries, opts);
    ASSERT_TRUE(rendered.ok()) << rendered.status();
    EXPECT_GE(rendered->width, static_cast<int>(opts.title.size()) * 8 + 22);
    const auto decoded = ::yaze::util::DecodePng(rendered->png_bytes);
    ASSERT_TRUE(decoded.ok()) << decoded.status();
    const auto& entry = entries.front();
    int red_pixels = 0;
    const int side = 16 * scale;
    for (int y = entry.cell_y; y < entry.cell_y + side; ++y) {
      for (int x = entry.cell_x; x < entry.cell_x + side; ++x) {
        const auto i = 4 * (y * decoded->width + x);
        ASSERT_LT(i + 2, decoded->rgba.size());
        if (decoded->rgba[i] == 248 && decoded->rgba[i + 1] == 112 &&
            decoded->rgba[i + 2] == 112)
          ++red_pixels;
      }
    }
    EXPECT_GT(red_pixels, 0) << "Missing marker at scale " << scale;
  }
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

// Optional private fixture. The two special maps require the extended palette
// addresses from the saved project. A bare cartridge cannot supply them.
TEST(OverworldTile16CatalogTest, PublishedReadersAgreeOnTheVerifiedCartridge) {
  namespace fs = std::filesystem;
  const auto fixture = test::FindOracleRomFixture();
  if (fixture.empty())
    GTEST_SKIP() << "No Oracle fixture";
  const auto cartridge = fs::absolute(fixture);
  const auto bundle = cartridge.parent_path().parent_path().parent_path();
  const auto descriptor = bundle / "project.yaze";
  auto receipt = cartridge;
  receipt.replace_extension(".build.json");
  if (bundle.extension() != ".yazeproj" || !fs::is_regular_file(descriptor) ||
      !fs::is_regular_file(receipt)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a published Oracle Build";
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(fixture).ok());
  const auto before = rom.vector();
  const auto png = test::UniqueTempPath("compiled_sky", ".png");
  const auto json = test::UniqueTempPath("compiled_tiles", ".json");
  const std::string context = "--project-context=" + descriptor.string();
  const std::string proof = "--compiled-build-receipt=" + receipt.string();
  OverworldRenderCommandHandler renderer;
  OverworldTile16CatalogCommandHandler catalog;
  std::string text;
  auto status = renderer.Run({"--screen=0x8E", "--out=" + png.string(), context,
                              proof, "--format=json"},
                             &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  const auto render = nlohmann::json::parse(text);
  EXPECT_GT(fs::file_size(png), 0u);
  EXPECT_EQ(render.at("graphics_preview"), "off");
  EXPECT_EQ(render.at("graphics_preview_applied"), false);
  const auto& build = render.at("compiled_build");
  EXPECT_EQ(build.at("graphics_pixels"), "compiled_rom");
  EXPECT_EQ(build.at("source_tree_rehashed"), false);
  status = catalog.Run(
      {"--map=0x8F", "--scope=map", "--limit=0", "--out-json=" + json.string(),
       context, proof, "--format=json"},
      &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  const auto doc = nlohmann::json::parse(std::ifstream(json));
  EXPECT_EQ(nlohmann::json::parse(text).at("compiled_build"), build);
  EXPECT_EQ(doc.at("compiled_build"), build);

  // The same ordinary Save and Build must let a reviewer follow the coast
  // through the entrance into Zora Temple on the very same cartridge.
  DungeonRenderCommandHandler temple;
  const auto room = test::UniqueTempPath("compiled_temple", ".png");
  status =
      temple.Run({"--room=0x028", "--graphics-entrance=0x25",
                  "--output=" + room.string(), context, proof, "--format=json"},
                 &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_GT(fs::file_size(room), 0u);
  const auto evidence = nlohmann::json::parse(text).at("compiled_build");
  for (const auto key :
       {"base_rom_sha256", "output_rom_sha256", "receipt_sha256",
        "project_metadata", "graphics_pixels"}) {
    EXPECT_EQ(evidence.at(key), build.at(key)) << key;
  }
  if (build.contains("native_save_sha256")) {
    EXPECT_EQ(evidence.at("native_save_sha256"),
              build.at("native_save_sha256"));
  }
  fs::remove(room);

  DungeonActionReviewCommandHandler contact;
  status =
      contact.Run({"--room=0x028", "--graphics-entrance=0x25", context, proof,
                   "--approach=31,54", "--cue=31,43", "--contact=31,36",
                   "--wrong-try=29,37", "--return=31,38", "--format=json"},
                  &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  const auto review = nlohmann::json::parse(text);
  EXPECT_EQ(review.at("gameplay_verified"), false);
  EXPECT_EQ(review.at("compiled_build").at("receipt_sha256"),
            build.at("receipt_sha256"));
  EXPECT_EQ(doc.at("graphics_preview"), "off");
  EXPECT_EQ(doc.at("graphics_preview_applied"), false);
  int cells = 0;
  for (const auto& tile : doc.at("tiles"))
    cells += tile.at("usage_map").get<int>();
  EXPECT_EQ(cells, 32 * 32);

  // The summit shares its atlas across two physical pages. An area query
  // includes IDs used only on the neighboring page. A raw slot fallback
  // must not turn into a reusable drawing or an external preview source.
  status = catalog.Run({"--map=0xBA", "--scope=area", "--limit=0", context,
                        proof, "--format=json"},
                       &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  const auto area = nlohmann::json::parse(text);
  if (area.at("compiled_build").contains("resident_graphics")) {
    int mapped_cells = 0;
    for (const auto& tile : area.at("tiles")) {
      EXPECT_EQ(tile.at("physical_page"), 0xBA);
      const bool mapped = tile.at("display_override");
      if (mapped)
        mapped_cells += tile.at("usage_map").get<int>();
      EXPECT_EQ(tile.contains("display_words"), mapped);
      EXPECT_EQ(tile.at("graphics_safe"), mapped);
      EXPECT_EQ(tile.at("palette_safe"), mapped);
      for (const auto& part : tile.at("quadrants")) {
        EXPECT_EQ(part.at("source"),
                  mapped ? "compiled_resident" : "unmapped_resident");
        EXPECT_EQ(part.at("graphics_valid"), mapped);
        EXPECT_EQ(part.contains("display_priority"), mapped);
        EXPECT_TRUE(part.at("sheet").is_null());
      }
    }
    EXPECT_EQ(mapped_cells, 32 * 32);
  }
  // A resident preview is strictly an output. A second, independently
  // loaded editable ROM must reproduce the Build's entire two-page image.
  const auto output = test::UniqueTempPath("village_preview");
  const auto target = "--preview-out=" + output.string();
  const auto other = test::UniqueTempPath("village_edit", ".png");
  const auto preview = output / "preview-v1.json";
  const auto refusal = renderer.Run({"--screen=0xA1", "--out=" + other.string(),
                                     context, target, "--format=json"},
                                    &rom, &text);
  EXPECT_FALSE(refusal.ok());
  EXPECT_FALSE(fs::exists(output));
  EXPECT_FALSE(fs::exists(other));
  const auto missing = renderer.Run({"--screen=0x1E", "--out=" + other.string(),
                                     context, proof, target, "--format=json"},
                                    &rom, &text);
  EXPECT_FALSE(missing.ok());
  EXPECT_FALSE(fs::exists(output));
  EXPECT_FALSE(fs::exists(other));

  const auto occupied = renderer.Run({"--screen=0xA1", "--out=" + png.string(),
                                      context, proof, target, "--format=json"},
                                     &rom, &text);
  EXPECT_FALSE(occupied.ok());
  EXPECT_FALSE(fs::exists(output));
  ASSERT_TRUE(fs::remove(png));
  status = renderer.Run({"--screen=0xA1", "--out=" + png.string(), context,
                         proof, target, "--format=json"},
                        &rom, &text);
  ASSERT_TRUE(status.ok()) << status;
  const auto snapshot = nlohmann::json::parse(text);
  ASSERT_TRUE(fs::is_regular_file(preview));
  EXPECT_TRUE(fs::equivalent(snapshot.at("preview_export").get<std::string>(),
                             preview));
  EXPECT_EQ(snapshot.at("graphics_preview_applied"), false);
  EXPECT_EQ(snapshot.at("screens"), nlohmann::json::array({"0xA0", "0xA1"}));
  const auto duplicate =
      renderer.Run({"--screen=0xA1", "--out=" + other.string(), context, proof,
                    target, "--format=json"},
                   &rom, &text);
  EXPECT_FALSE(duplicate.ok());
  EXPECT_FALSE(fs::exists(other));
  EXPECT_TRUE(fs::is_regular_file(preview));
  Rom editable;
  const auto input =
      fs::exists(bundle / "work.sfc") ? bundle / "work.sfc" : bundle / "rom";
  ASSERT_TRUE(editable.LoadFromFile(input.string()).ok());
  status =
      renderer.Run({"--screen=0xA0", "--out=" + other.string(), context,
                    "--graphics-preview=" + preview.string(), "--format=json"},
                   &editable, &text);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(nlohmann::json::parse(text).at("graphics_preview_applied"), true);
  auto bytes = [](const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  EXPECT_TRUE(bytes(png) == bytes(other));
  EXPECT_FALSE(editable.dirty());
  fs::remove_all(output);
  fs::remove(other);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(rom.vector(), before);
  std::error_code ec;
  fs::remove(png, ec);
  fs::remove(json, ec);
}

}  // namespace
}  // namespace yaze::cli::handlers
