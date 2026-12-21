#include "app/editor/overworld/project_graphics_import.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/editor/overworld/catalog_drop_plan.h"
#include "app/gfx/types/snes_color_math.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/zscream_custom_layout.h"

namespace yaze::editor {
namespace {

std::vector<uint8_t> Glyph(uint8_t index, bool transparent_edge = false) {
  snes_tile8 tile{};
  std::fill(std::begin(tile.data), std::end(tile.data), index);
  if (transparent_edge) {
    std::fill(std::begin(tile.data) + 1, std::end(tile.data), 0);
  }
  return gfx::PackBppTile(tile, 4);
}

gfx::Tile16 Background(uint8_t palette = 7) {
  const gfx::TileInfo q(0, palette, false, false, false);
  return gfx::Tile16(q, q, q, q);
}

class ProjectGraphicsImportTest : public testing::Test {
 protected:
  void SetUp() override {
    gfx::SnesPalette main, aux;
    for (int i = 0; i < 35; ++i)
      main.AddColor(gfx::SnesColor(uint16_t{0}));
    for (int i = 0; i < 21; ++i)
      aux.AddColor(gfx::SnesColor(uint16_t{0}));
    owner_.palette_groups.overworld_main.AddPalette(main);
    owner_.palette_groups.overworld_aux.AddPalette(aux);
    context_.owner = &owner_;
    context_.characters.resize(64);
    context_.characters[0].fill(1);
    context_.palette[7 * 16 + 1] = 0x7C00;  // Exact current blue background.
    context_.definitions.assign(32, Background());
    context_.grid_width = 2;
    context_.grid_height = 1;
    context_.grid = {0, 1};
    for (int p = 1; p < 8; ++p) {
      context_.palette_addresses[5 * 16 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldMain, 0, 20 + p};
      context_.palette_addresses[5 * 16 + 8 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldAux, 0, p - 1};
      context_.palette_addresses[6 * 16 + p] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kOverworldMain, 0, 27 + p};
    }
    ProjectImportPalette palette;
    palette.id = "timber";
    palette.colors[1] = 0x001F;
    palette.characters = Glyph(1);
    asset_.width = 1;
    asset_.height = 1;
    asset_.palettes.push_back(palette);
    asset_.cells.resize(1);
    asset_.cells[0].quadrants[0] = {false, "timber", 0, false, false};
    bindings_.resource_first_character = 16;
    bindings_.target_resource.assign(16 * 32, 0);
    bindings_.palettes.push_back({"timber", 5, 16, 8});
    bindings_.first_tile16 = 10;
    bindings_.owned_tile16_count = 8;
  }

  zelda3::GameData owner_;
  ProjectGraphicsImportContext context_;
  ProjectGraphicsImportAsset asset_;
  ProjectGraphicsImportBindings bindings_;
};

TEST_F(ProjectGraphicsImportTest, ExactOpaqueArtPlansWithoutMutatingAnyOwner) {
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->definitions.size(), 1);
  EXPECT_EQ(plan->stamp.at(0, 0), 10);
  const auto& q = zelda3::Tile16QuadrantInfo(plan->definitions[0].tile_data, 0);
  EXPECT_EQ(q.id_, 16);
  EXPECT_EQ(q.palette_, 5);
  EXPECT_EQ(std::vector<uint8_t>(plan->resource_after.begin(),
                                 plan->resource_after.begin() + 32),
            Glyph(1));
  ASSERT_EQ(plan->palette_changes.size(), 1);
  EXPECT_EQ(plan->palette_changes[0].group_name, "ow_main");
  EXPECT_EQ(plan->palette_changes[0].palette_index, 0);
  EXPECT_EQ(plan->palette_changes[0].color_index, 21);
  EXPECT_EQ(plan->palette_changes[0].new_color.snes(), 0x001F);
  EXPECT_EQ(owner_.palette_groups.overworld_main[0][21].snes(), 0);
  EXPECT_EQ(context_.definitions[10], Background());
  EXPECT_TRUE(std::all_of(bindings_.target_resource.begin(),
                          bindings_.target_resource.end(),
                          [](uint8_t b) { return b == 0; }));
}

TEST_F(ProjectGraphicsImportTest, FullyTransparentCellsRetainTheirCurrentIds) {
  asset_.width = 2;
  asset_.cells.resize(2);
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->stamp.at(1, 0), 1);
  ASSERT_EQ(plan->definitions.size(), 1);
  EXPECT_EQ(plan->definitions[0].tile_id, 10);
}

TEST_F(ProjectGraphicsImportTest, QuadrantPriorityReachesTheDefinitionWord) {
  asset_.width = 2;
  asset_.cells.resize(2);
  asset_.cells[1] = asset_.cells[0];
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->definitions.size(), 1);
  EXPECT_FALSE(
      zelda3::Tile16QuadrantInfo(plan->definitions[0].tile_data, 0).over_);

  asset_.cells[1].quadrants[0].priority = true;
  plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->definitions.size(), 2);
  EXPECT_EQ(plan->stamp.tile_ids, (std::vector<int>{10, 11}));
  const auto& low =
      zelda3::Tile16QuadrantInfo(plan->definitions[0].tile_data, 0);
  const auto& high =
      zelda3::Tile16QuadrantInfo(plan->definitions[1].tile_data, 0);
  EXPECT_FALSE(low.over_);
  EXPECT_TRUE(high.over_);
  EXPECT_EQ(high.id_, low.id_);
  EXPECT_EQ(high.palette_, low.palette_);
  EXPECT_EQ(gfx::TileInfoToWord(high), gfx::TileInfoToWord(low) | 0x2000);
}

TEST_F(ProjectGraphicsImportTest, PriorityOnAnAllTransparentGlyphRefuses) {
  asset_.palettes[0].characters = Glyph(0);
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_TRUE(plan->definitions.empty());
  asset_.cells[0].quadrants[0].priority = true;
  plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ProjectGraphicsImportTest, PriorityOnATransparentQuadrantRefuses) {
  ASSERT_TRUE(asset_.cells[0].quadrants[1].transparent);
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  asset_.cells[0].quadrants[1].priority = true;
  plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(std::string(plan.status().message()).find("priority"),
            std::string::npos);
}

TEST_F(ProjectGraphicsImportTest,
       AlphaComposesExactResolvedBackgroundInFreeColor) {
  asset_.palettes[0].characters = Glyph(1, true);
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->definitions.size(), 1);
  const auto& q = zelda3::Tile16QuadrantInfo(plan->definitions[0].tile_data, 0);
  const auto tile =
      gfx::UnpackBppTile(plan->resource_after,
                         (q.id_ - bindings_.resource_first_character) * 32, 4);
  EXPECT_EQ(tile.data[0], 1);
  EXPECT_TRUE(std::all_of(std::begin(tile.data) + 1, std::end(tile.data),
                          [](uint8_t p) { return p == 2; }));
  const auto blue =
      std::find_if(plan->palette_changes.begin(), plan->palette_changes.end(),
                   [](const auto& change) { return change.color_index == 22; });
  ASSERT_NE(blue, plan->palette_changes.end());
  EXPECT_EQ(blue->new_color.snes(), 0x7C00);
}

TEST_F(ProjectGraphicsImportTest, AlphaRefusesInsteadOfQuantizingFullPalette) {
  asset_.palettes[0].characters = Glyph(1, true);
  for (int p = 1; p < 16; ++p) {
    if (p != 8)
      asset_.palettes[0].colors[p] = 0x0100 + p;
  }
  const auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(plan.status().message()).find("background color"),
            std::string::npos);
  EXPECT_EQ(owner_.palette_groups.overworld_main[0][21].snes(), 0);
}

TEST_F(ProjectGraphicsImportTest, LowAndHighHalvesUseDistinctResolvedRecords) {
  snes_tile8 tile{};
  std::fill(std::begin(tile.data), std::end(tile.data), 1);
  tile.data[0] = 9;
  asset_.palettes[0].characters = gfx::PackBppTile(tile, 4);
  asset_.palettes[0].colors[9] = 0x03E0;
  auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->palette_changes.size(), 2);
  const auto high = std::find_if(
      plan->palette_changes.begin(), plan->palette_changes.end(),
      [](const auto& change) { return change.group_name == "ow_aux"; });
  ASSERT_NE(high, plan->palette_changes.end());
  EXPECT_EQ(high->palette_index, 0);
  EXPECT_EQ(high->color_index, 0);
  EXPECT_EQ(high->new_color.snes(), 0x03E0);
}

TEST_F(ProjectGraphicsImportTest, ConflictingAliasRefusesBeforeMutation) {
  asset_.palettes[0].colors[9] = 0x03E0;
  context_.palette_addresses[5 * 16 + 9] =
      context_.palette_addresses[5 * 16 + 1];
  const auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(owner_.palette_groups.overworld_main[0][21].snes(), 0);
}

TEST_F(ProjectGraphicsImportTest, ExistingPlacedPaletteConsumerIsProtected) {
  context_.definitions[1] = Background(5);
  const auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(plan.status().message()).find("existing"),
            std::string::npos);
}

TEST_F(ProjectGraphicsImportTest, OverlappingOwnedCharacterRangesRefuse) {
  auto second = asset_.palettes[0];
  second.id = "leaves";
  asset_.palettes.push_back(second);
  bindings_.palettes.push_back({"leaves", 6, 20, 8});
  const auto plan = PlanProjectGraphicsImport(asset_, bindings_, context_);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(ProjectGraphicsImportLoaderTest,
     HashMismatchAndEscapingResourceAreRefused) {
  const auto directory =
      std::filesystem::temp_directory_path() /
      ("yaze_project_graphics_import_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup{directory};
  const auto glyph = Glyph(1);
  std::ofstream(directory / "glyph.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(glyph.data()), glyph.size());
  nlohmann::json catalog = {{"schema_version", 2},
                            {"profiles", nlohmann::json::object()},
                            {"bindings", nlohmann::json::array()}};
  catalog["resources"]["art"] = {{"format", "snes4bpp"},
                                 {"byte_count", 32},
                                 {"path", "glyph.bin"},
                                 {"sha256", std::string(64, '0')}};
  std::ofstream(directory / "catalog.json") << catalog.dump();
  std::ofstream(directory / "logical.json")
      << nlohmann::json({{"catalog", "catalog.json"}}).dump();
  auto loaded = LoadProjectGraphicsImport(directory / "logical.json");
  EXPECT_EQ(loaded.status().code(), absl::StatusCode::kDataLoss);
  catalog["resources"]["art"]["sha256"] =
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(glyph.data()), glyph.size()));
  std::ofstream(directory / "catalog.json") << catalog.dump();
  auto words = nlohmann::json::array();
  for (int i = 0; i < 16; ++i)
    words.push_back(nullptr);
  words[1] = 0x001F;
  nlohmann::json logical = {
      {"catalog", "catalog.json"},
      {"tile16_grid_size", {1, 1}},
      {"resources",
       {{{"logical_palette", "timber"},
         {"resource_id", "art"},
         {"characters", 1},
         {"bytes", 32}}}},
      {"palette_groups",
       {{{"logical_palette", "timber"}, {"BGR555_words", words}}}},
      {"tile16_cells",
       {{{"x", 0},
         {"y", 0},
         {"quadrants",
          {{{"logical_palette", "timber"},
            {"logical_character", 0},
            {"hflip", false},
            {"vflip", false}},
           {{"transparent", true}},
           {{"transparent", true}},
           {{"transparent", true}}}}}}}};
  std::ofstream(directory / "logical.json") << logical.dump();
  loaded = LoadProjectGraphicsImport(directory / "logical.json");
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ(loaded->palettes.size(), 1);
  EXPECT_EQ(loaded->palettes[0].colors[1], uint16_t{0x001F});
  EXPECT_EQ(loaded->palettes[0].characters, glyph);
  catalog["resources"]["art"]["path"] = "../glyph.bin";
  std::ofstream(directory / "catalog.json") << catalog.dump();
  loaded = LoadProjectGraphicsImport(directory / "logical.json");
  EXPECT_FALSE(loaded.ok());
}

TEST(ProjectGraphicsImportLoaderTest, OptionalQuadrantPriorityIsStrict) {
  const auto directory =
      std::filesystem::temp_directory_path() /
      ("yaze_project_graphics_priority_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(directory);
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  } cleanup{directory};
  const auto glyph = Glyph(1);
  std::ofstream(directory / "glyph.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(glyph.data()), glyph.size());
  nlohmann::json catalog = {{"schema_version", 2},
                            {"profiles", nlohmann::json::object()},
                            {"bindings", nlohmann::json::array()}};
  catalog["resources"]["art"] = {
      {"format", "snes4bpp"},
      {"byte_count", 32},
      {"path", "glyph.bin"},
      {"sha256",
       core::ComputeSourceArtifactSha256(std::string_view(
           reinterpret_cast<const char*>(glyph.data()), glyph.size()))}};
  std::ofstream(directory / "catalog.json") << catalog.dump();
  auto words = nlohmann::json::array();
  for (int i = 0; i < 16; ++i)
    words.push_back(nullptr);
  words[1] = 0x001F;
  const nlohmann::json art = {{"logical_palette", "timber"},
                              {"logical_character", 0},
                              {"hflip", false},
                              {"vflip", false}};
  const auto load = [&](const nlohmann::json& first,
                        const nlohmann::json& second) {
    nlohmann::json logical = {
        {"catalog", "catalog.json"},
        {"tile16_grid_size", {1, 1}},
        {"resources",
         {{{"logical_palette", "timber"},
           {"resource_id", "art"},
           {"characters", 1},
           {"bytes", 32}}}},
        {"palette_groups",
         {{{"logical_palette", "timber"}, {"BGR555_words", words}}}},
        {"tile16_cells",
         {{{"x", 0},
           {"y", 0},
           {"quadrants",
            {first,
             second,
             {{"transparent", true}},
             {{"transparent", true}}}}}}}};
    std::ofstream(directory / "logical.json") << logical.dump();
    return LoadProjectGraphicsImport(directory / "logical.json");
  };

  auto prioritized = art;
  prioritized["priority"] = true;
  auto loaded = load(prioritized, art);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_TRUE(loaded->cells[0].quadrants[0].priority);
  EXPECT_FALSE(loaded->cells[0].quadrants[1].priority);

  prioritized["priority"] = "yes";
  EXPECT_EQ(load(prioritized, art).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      load(art, {{"transparent", true}, {"priority", false}}).status().code(),
      absl::StatusCode::kInvalidArgument);
}

class CatalogDropPlanTest : public testing::Test {
 protected:
  void SetUp() override {
    context_.owner = &owner_;
    context_.characters.resize(32);
    // Tile8 0: solid index 1 (background).
    context_.characters[0].fill(1);
    // Tile8 1: asymmetric 3bpp pattern (top-left pixel = 2, rest = 1).
    context_.characters[1].fill(1);
    context_.characters[1][0] = 2;
    // Tile8 2: 4bpp high-half pattern (pixel 0 = 9, rest = 1).
    context_.characters[2].fill(1);
    context_.characters[2][0] = 9;

    // Palette row 7: index 1 = blue (0x7C00), index 2 = red (0x001F).
    context_.palette[7 * 16 + 1] = 0x7C00;
    context_.palette[7 * 16 + 2] = 0x001F;
    // Palette row 5: index 1 = blue (0x7C00), index 2 = green (0x03E0),
    // index 9 (4bpp high half) = yellow (0x03FF).
    context_.palette[5 * 16 + 1] = 0x7C00;
    context_.palette[5 * 16 + 2] = 0x03E0;
    context_.palette[5 * 16 + 9] = 0x03FF;

    // Tile16 0: all background (tile8 0, pal 7).
    const gfx::TileInfo bg(0, 7, false, false, false);
    context_.definitions.assign(16, gfx::Tile16(bg, bg, bg, bg));
    // Tile16 3: same tile8 IDs as Tile16 0, but quadrant 0 uses palette 5
    // (where index 1 is also blue, so let's make palette 6 index 1 = red).
    context_.palette[6 * 16 + 1] = 0x001F;
    const gfx::TileInfo red_same_id(0, 6, false, false, false);
    context_.definitions[3] = gfx::Tile16(red_same_id, bg, bg, bg);
    // Tile16 4: same pixels as Tile16 3, but quadrant 0 has priority = true.
    const gfx::TileInfo red_prio(0, 6, false, false, true);
    context_.definitions[4] = gfx::Tile16(red_prio, bg, bg, bg);
    // Tile16 5: quadrant 0 uses tile8 1 (pal 7), different tile8 ID from 0.
    const gfx::TileInfo q_tile1(1, 7, false, false, false);
    context_.definitions[5] = gfx::Tile16(q_tile1, bg, bg, bg);
    // Tile16 6: quadrant 0 uses tile8 2 (pal 5, 4bpp high half).
    const gfx::TileInfo q_tile2(2, 5, false, false, false);
    context_.definitions[6] = gfx::Tile16(q_tile2, bg, bg, bg);

    context_.grid_width = 4;
    context_.grid_height = 2;
    context_.grid.assign(8, 0);
  }

  zelda3::GameData owner_;
  ProjectGraphicsImportContext context_;
};

TEST_F(CatalogDropPlanTest,
       IndexedAndRgbaExactTile16ReuseWithTransparencyOverTarget) {
  // Indexed 3bpp art: quadrant 0 opaque red (0x001F), quadrants 1..3
  // transparent (index 0) -> composes over blue background to match Tile16 3
  // (which shares tile8 ID 0 in all 4 quadrants!).
  CatalogAssetPreview indexed;
  indexed.width = 16;
  indexed.height = 16;
  indexed.bpp = 3;
  indexed.palette = {0x0000, 0x001F, 0x03E0, 0x7C00,
                     0x0000, 0x0000, 0x0000, 0x0000};
  indexed.indexed_pixels.assign(256, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      indexed.indexed_pixels[y * 16 + x] = 1;
    }
  }

  auto plan = PlanCatalogDrop(indexed, context_, 1, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_TRUE(plan->can_place);
  EXPECT_EQ(plan->reused_cells, 1);
  EXPECT_EQ(plan->reused_characters, 1);
  EXPECT_EQ(plan->new_characters, 0);
  EXPECT_EQ(plan->new_definitions, 0);
  ASSERT_EQ(plan->result.stamp.tile_ids, (std::vector<int>{3}));
  EXPECT_TRUE(plan->result.definitions.empty());
  EXPECT_TRUE(plan->result.palette_changes.empty());
  EXPECT_TRUE(plan->result.resource_after.empty());
  ASSERT_EQ(plan->rgba.size(), 16u * 16u * 4u);
  // Pixel (0,0) is red (255, 0, 0, 255); pixel (8,0) is underlying blue
  // (0, 0, 255, 255).
  EXPECT_EQ(plan->rgba[0], 255);
  EXPECT_EQ(plan->rgba[1], 0);
  EXPECT_EQ(plan->rgba[2], 0);
  EXPECT_EQ(plan->rgba[3], 255);
  EXPECT_EQ(plan->rgba[8 * 4 + 0], 0);
  EXPECT_EQ(plan->rgba[8 * 4 + 1], 0);
  EXPECT_EQ(plan->rgba[8 * 4 + 2], 255);
  EXPECT_EQ(plan->rgba[8 * 4 + 3], 255);

  // Equivalent exact-BGR555 RGBA art must produce the exact same plan.
  CatalogAssetPreview rgba;
  rgba.width = 16;
  rgba.height = 16;
  rgba.is_rgba = true;
  rgba.rgba_source_loaded = true;
  rgba.rgba_pixels.assign(256 * 4, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const size_t p = (y * 16 + x) * 4;
      rgba.rgba_pixels[p + 0] = 255;
      rgba.rgba_pixels[p + 1] = 0;
      rgba.rgba_pixels[p + 2] = 0;
      rgba.rgba_pixels[p + 3] = 255;
    }
  }
  auto rgba_plan = PlanCatalogDrop(rgba, context_, 1, 0);
  ASSERT_TRUE(rgba_plan.ok()) << rgba_plan.status();
  EXPECT_TRUE(rgba_plan->can_place);
  EXPECT_EQ(rgba_plan->result.stamp.tile_ids, plan->result.stamp.tile_ids);
  EXPECT_EQ(rgba_plan->rgba, plan->rgba);
}

TEST_F(CatalogDropPlanTest, FourBppHighHalfMatchesExistingTile16) {
  // Place Tile16 6 (which uses tile8 2 with 4bpp high-half index 9 = 0x03FF)
  // at (0,0), then drop 4bpp indexed art that matches its exact BGR555.
  context_.grid[0] = 6;
  CatalogAssetPreview art;
  art.width = 16;
  art.height = 16;
  art.bpp = 4;
  art.palette.assign(16, 0);
  art.palette[1] = 0x7C00;
  art.palette[9] = 0x03FF;  // 4bpp high half color.
  art.indexed_pixels.assign(256, 0);
  art.indexed_pixels[0] = 9;

  auto plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_TRUE(plan->can_place);
  EXPECT_EQ(plan->reused_cells, 1);
  EXPECT_EQ(plan->new_characters, 0);
  EXPECT_EQ(plan->new_definitions, 0);
  EXPECT_EQ(plan->result.stamp.tile_ids, (std::vector<int>{6}));
}

TEST_F(CatalogDropPlanTest, QuadrantPriorityMismatchRefusesExistingTile16) {
  // Target cell has priority=true on quadrant 0 (Tile16 4), except we overwrite
  // Tile16 3 to be the only red-quadrant-0 definition (priority=false).
  context_.grid[0] = 4;
  const gfx::TileInfo bg(0, 7, false, false, false);
  const gfx::TileInfo blue_prio(0, 7, false, false, true);
  context_.definitions[4] = gfx::Tile16(blue_prio, bg, bg, bg);

  CatalogAssetPreview art;
  art.width = 16;
  art.height = 16;
  art.bpp = 3;
  art.palette = {0x0000, 0x001F, 0, 0, 0, 0, 0, 0};
  art.indexed_pixels.assign(256, 0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      art.indexed_pixels[y * 16 + x] = 1;
    }
  }

  auto plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(plan->can_place);
  EXPECT_EQ(plan->reused_cells, 0);
  EXPECT_EQ(plan->new_definitions, 1);
  EXPECT_EQ(plan->new_characters, 0);
  EXPECT_EQ(plan->reused_characters, 1);
  EXPECT_TRUE(plan->result.stamp.tile_ids.empty());
  EXPECT_NE(plan->reason.find("priority"), std::string::npos);
}

TEST_F(CatalogDropPlanTest,
       BehaviorPreservationRefusesUnknownAndChecksReliableCollisionTable) {
  // Art matches Tile16 5 (which uses tile8 1 in quadrant 0), while target
  // Tile16 0 uses tile8 0 in quadrant 0.
  CatalogAssetPreview art;
  art.width = 16;
  art.height = 16;
  art.bpp = 3;
  art.palette = {0x0000, 0x001F, 0, 0, 0, 0, 0, 0};
  art.indexed_pixels.assign(256, 0);
  art.indexed_pixels[0] = 1;  // Top-left pixel red -> matches Tile16 5.

  // Without ROM: behavior is unknown -> conservatively refuse!
  auto no_rom_plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(no_rom_plan.ok()) << no_rom_plan.status();
  EXPECT_FALSE(no_rom_plan->can_place);
  EXPECT_EQ(no_rom_plan->reused_cells, 0);
  EXPECT_EQ(no_rom_plan->new_definitions, 1);
  EXPECT_TRUE(no_rom_plan->result.stamp.tile_ids.empty());
  EXPECT_NE(no_rom_plan->reason.find("unknown"), std::string::npos);

  // With ZScream V5 ROM marker: no global collision table -> refuse!
  Rom v5_rom;
  std::vector<uint8_t> v5_bytes(0x200000, 0);
  v5_bytes[zelda3::zscream::kVersionMarkerPc] =
      zelda3::zscream::kPerSheetCollisionMarker;
  ASSERT_TRUE(v5_rom.LoadFromData(v5_bytes).ok());
  owner_.set_rom(&v5_rom);
  auto v5_plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(v5_plan.ok()) << v5_plan.status();
  EXPECT_FALSE(v5_plan->can_place);

  // With vanilla ROM collision table:
  Rom vanilla_rom;
  std::vector<uint8_t> vanilla_bytes(0x100000, 0);
  const size_t table_offset =
      zelda3::kVersionConstantsMap.at(owner_.version).kOverworldTilesType;
  vanilla_bytes[table_offset + 0] = 0x02;
  vanilla_bytes[table_offset + 1] = 0x02;  // Matching collision type.
  ASSERT_TRUE(vanilla_rom.LoadFromData(vanilla_bytes).ok());
  owner_.set_rom(&vanilla_rom);

  auto matching_plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(matching_plan.ok()) << matching_plan.status();
  EXPECT_TRUE(matching_plan->can_place);
  EXPECT_EQ(matching_plan->reused_cells, 1);
  EXPECT_EQ(matching_plan->result.stamp.tile_ids, (std::vector<int>{5}));

  // Mismatched collision type -> refuse!
  vanilla_bytes[table_offset + 1] = 0x09;
  ASSERT_TRUE(vanilla_rom.LoadFromData(vanilla_bytes).ok());
  auto mismatch_plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(mismatch_plan.ok()) << mismatch_plan.status();
  EXPECT_FALSE(mismatch_plan->can_place);
  EXPECT_NE(mismatch_plan->reason.find("collision"), std::string::npos);
  owner_.set_rom(nullptr);
}

TEST_F(CatalogDropPlanTest,
       Tile8ReuseWithFlipsAndCompatiblePaletteCountsAndDeduplicatesNewArt) {
  // Attach vanilla ROM where tile8 0 and tile8 1 share collision type 0x00.
  Rom vanilla_rom;
  ASSERT_TRUE(vanilla_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  owner_.set_rom(&vanilla_rom);

  // 2x1 Tile16 drop (32x16) with two identical cells:
  // - Q0: pixel (7, 7) is green (0x03E0) over blue -> matches tile8 1 with
  //   hflip=true, vflip=true, and compatible palette row 5!
  // - Q1: pixel (0, 0) is white (0x7FFF) -> new character!
  // - Q2: pixel (7, 0) is white (0x7FFF) -> horizontal mirror of Q1, so
  //   deduplicates to the SAME 1 new character!
  // - Q3: transparent -> reuses tile8 0.
  // Both cells are identical -> deduplicates to 1 new Tile16 definition!
  CatalogAssetPreview art;
  art.width = 32;
  art.height = 16;
  art.bpp = 3;
  art.palette = {0x0000, 0x03E0, 0x7FFF, 0, 0, 0, 0, 0};
  art.indexed_pixels.assign(32 * 16, 0);
  for (int cell = 0; cell < 2; ++cell) {
    const int ox = cell * 16;
    art.indexed_pixels[7 * 32 + ox + 7] = 1;  // Q0 (7,7) green -> tile8 1 H+V
    art.indexed_pixels[0 * 32 + ox + 8] = 2;  // Q1 (0,0) white -> new char
    art.indexed_pixels[8 * 32 + ox + 7] = 2;  // Q2 (7,0) white -> H-mirror Q1
  }

  auto plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(plan->can_place);
  EXPECT_EQ(plan->reused_cells, 0);
  EXPECT_EQ(plan->reused_characters, 2);  // tile8 0 and tile8 1.
  EXPECT_EQ(plan->new_characters, 1);     // Q1 & Q2 deduplicated across H-flip.
  EXPECT_EQ(plan->new_definitions, 1);    // Both cells share 1 definition.
  EXPECT_TRUE(plan->result.stamp.tile_ids.empty());
  EXPECT_TRUE(plan->result.definitions.empty());
  EXPECT_TRUE(plan->result.palette_changes.empty());
  ASSERT_EQ(plan->rgba.size(), 32u * 16u * 4u);
  // Check white pixel in preview at (8, 0).
  EXPECT_EQ(plan->rgba[8 * 4 + 0], 255);
  EXPECT_EQ(plan->rgba[8 * 4 + 1], 255);
  EXPECT_EQ(plan->rgba[8 * 4 + 2], 255);
  EXPECT_EQ(plan->rgba[8 * 4 + 3], 255);
  owner_.set_rom(nullptr);
}

TEST_F(CatalogDropPlanTest, NonExactRgbaAndTranslucentAlphaBlockPlacement) {
  CatalogAssetPreview art;
  art.width = 16;
  art.height = 16;
  art.is_rgba = true;
  art.rgba_source_loaded = true;
  art.rgba_pixels.assign(256 * 4, 0);
  // Pixel (0,0): non-exact BGR555 red (250, 0, 0, 255).
  art.rgba_pixels[0] = 250;
  art.rgba_pixels[3] = 255;
  // Pixel (8,0): translucent red (255, 0, 0, 128) over blue (0, 0, 255).
  art.rgba_pixels[8 * 4 + 0] = 255;
  art.rgba_pixels[8 * 4 + 3] = 128;

  auto plan = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(plan->can_place);
  EXPECT_EQ(plan->reused_cells, 0);
  EXPECT_EQ(plan->new_characters, 2);
  EXPECT_EQ(plan->new_definitions, 1);
  EXPECT_TRUE(plan->result.stamp.tile_ids.empty());
  EXPECT_NE(plan->reason.find("BGR555"), std::string::npos);
  EXPECT_NE(plan->reason.find("translucent"), std::string::npos);
  // Non-exact pixel preserved in preview RGBA.
  EXPECT_EQ(plan->rgba[0], 250);
  EXPECT_EQ(plan->rgba[1], 0);
  EXPECT_EQ(plan->rgba[2], 0);
  EXPECT_EQ(plan->rgba[3], 255);
  // Translucent pixel composited over blue background.
  EXPECT_GT(plan->rgba[8 * 4 + 0], 100);
  EXPECT_GT(plan->rgba[8 * 4 + 2], 100);
  EXPECT_EQ(plan->rgba[8 * 4 + 3], 255);
}

TEST_F(CatalogDropPlanTest, DeterministicAndRejectsInvalidInputs) {
  CatalogAssetPreview art;
  art.width = 16;
  art.height = 16;
  art.bpp = 3;
  art.palette = {0x0000, 0x001F, 0, 0, 0, 0, 0, 0};
  art.indexed_pixels.assign(256, 0);
  art.indexed_pixels[0] = 1;

  auto first = PlanCatalogDrop(art, context_, 0, 0);
  auto second = PlanCatalogDrop(art, context_, 0, 0);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(first->can_place, second->can_place);
  EXPECT_EQ(first->reused_cells, second->reused_cells);
  EXPECT_EQ(first->reused_characters, second->reused_characters);
  EXPECT_EQ(first->new_characters, second->new_characters);
  EXPECT_EQ(first->new_definitions, second->new_definitions);
  EXPECT_EQ(first->reason, second->reason);
  EXPECT_EQ(first->rgba, second->rgba);
  EXPECT_EQ(first->result.stamp.tile_ids, second->result.stamp.tile_ids);

  // Out-of-bounds anchor.
  EXPECT_EQ(PlanCatalogDrop(art, context_, 4, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
  // Buffer size mismatch.
  art.indexed_pixels.pop_back();
  EXPECT_EQ(PlanCatalogDrop(art, context_, 0, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
  // Color exceeds BGR555.
  art.indexed_pixels.push_back(0);
  art.palette[1] = 0x8000;
  EXPECT_EQ(PlanCatalogDrop(art, context_, 0, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
}

}  // namespace
}  // namespace yaze::editor
