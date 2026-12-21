#include "app/editor/graphics/graphics_usage_palette.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/project_graphics_assets_panel.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "core/custom_gfx_manifest.h"
#include "core/palette_catalog.h"
#include "core/project.h"
#include "core/sheet_associations.h"
#include "gtest/gtest.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

// The manifest path resolves symlinks and Windows 8.3 names (/var vs
// /private/var, RUNNER~1), so compare file identity, not spelling.
void ExpectSamePalettePath(const std::optional<std::filesystem::path>& actual,
                           const std::filesystem::path& expected) {
  ASSERT_TRUE(actual.has_value()) << expected;
  std::error_code ec;
  EXPECT_TRUE(std::filesystem::equivalent(*actual, expected, ec))
      << *actual << " vs " << expected << " " << ec.message();
}

gfx::SnesPalette MakeTestPalette(size_t count, uint16_t base_color) {
  std::vector<gfx::SnesColor> colors;
  colors.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    colors.emplace_back(static_cast<uint16_t>((base_color + i) & 0x7FFF));
  }
  return gfx::SnesPalette(colors);
}

void PopulateMinimalGameDataPalettes(zelda3::GameData& data) {
  data.palette_groups.dungeon_main.AddPalette(MakeTestPalette(90, 0x0100));
  data.palette_groups.overworld_main.AddPalette(MakeTestPalette(35, 0x0200));
  data.palette_groups.overworld_aux.AddPalette(MakeTestPalette(21, 0x0300));
  data.palette_groups.global_sprites.AddPalette(MakeTestPalette(60, 0x0400));
  data.palette_groups.sprites_aux1.AddPalette(MakeTestPalette(7, 0x0500));
  data.palette_groups.sprites_aux2.AddPalette(MakeTestPalette(7, 0x0600));
  data.palette_groups.sprites_aux3.AddPalette(MakeTestPalette(7, 0x0700));
  data.palette_groups.hud.AddPalette(MakeTestPalette(32, 0x0800));
}

void WriteBgr555PalFile(const std::filesystem::path& path,
                        const std::vector<uint16_t>& words) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (uint16_t w : words) {
    const uint8_t lo = static_cast<uint8_t>(w & 0xFF);
    const uint8_t hi = static_cast<uint8_t>((w >> 8) & 0xFF);
    out.put(static_cast<char>(lo));
    out.put(static_cast<char>(hi));
  }
}

TEST(GraphicsUsagePaletteTest, OutdoorSpriteMajorityAndTieUseGlobalBanks) {
  zelda3::GameData data;
  PopulateMinimalGameDataPalettes(data);
  data.palette_groups.global_sprites.AddPalette(MakeTestPalette(60, 0x0600));
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  auto& maps = inventory.sheets[0x90].usage.ow_areas_sprite;
  for (int expected : {1, 0}) {
    maps = {0x01, 0x41, 0x42};
    if (!expected)
      maps = {0x01, 0x41};
    const auto pick =
        ResolveUsageDefaultPalette(0x90, &data, inventory, nullptr, nullptr);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->group, "global_sprites");
    EXPECT_EQ(pick->palette, expected);
    EXPECT_EQ(pick->row, 0);
  }
}

TEST(GraphicsUsagePaletteTest, CustomEightKeepsTransparentSlotAndLastColor) {
  zelda3::GameData data;
  GraphicsPaletteSelection selection;
  selection.group.clear();
  selection.row = 0;
  selection.custom_palette = MakeTestPalette(8, 0x0300);
  auto preview = ResolveGraphicsPreviewPalette(data, selection);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_EQ(preview->row_count, 1);
  for (int index = 1; index < 8; ++index)
    EXPECT_EQ(preview->colors[index].snes(), 0x0300 + index);
  selection.custom_palette = MakeTestPalette(7, 0x0200);
  preview = ResolveGraphicsPreviewPalette(data, selection);
  ASSERT_TRUE(preview.ok()) << preview.status();
  for (int index = 1; index < 8; ++index)
    EXPECT_EQ(preview->colors[index].snes(), 0x0200 + index - 1);
}

TEST(GraphicsUsagePaletteTest, PackedAndExplicitRowsKeepTheirOwnStride) {
  zelda3::GameData data;
  PopulateMinimalGameDataPalettes(data);
  GraphicsPaletteSelection selection;
  selection.group = "global_sprites";
  selection.row = 3;
  auto low = ResolveGraphicsPreviewPalette(data, selection);
  ASSERT_TRUE(low.ok()) << low.status();
  EXPECT_EQ(low->row_count, 4);
  EXPECT_EQ(low->colors[1].snes(), 0x0400 + 45);
  selection.half_offset = 8;
  auto high = ResolveGraphicsPreviewPalette(data, selection);
  ASSERT_TRUE(high.ok()) << high.status();
  EXPECT_EQ(high->colors[7].snes(), 0x0400 + 59);
  selection.group.clear();
  selection.custom_palette = MakeTestPalette(256, 0x1000);
  selection.row = 14;
  auto scene = ResolveGraphicsPreviewPalette(data, selection);
  ASSERT_TRUE(scene.ok()) << scene.status();
  EXPECT_EQ(scene->row_count, 16);
  EXPECT_EQ(scene->colors[1].snes(), 0x10E9);
  EXPECT_EQ(scene->colors[7].snes(), 0x10EF);
}

TEST(GraphicsUsagePaletteTest, RoleFallbackUsesSheetIdPartition) {
  // Without inventory or palette groups, resolution returns nullopt.
  EXPECT_FALSE(
      ResolveUsageDefaultPalette(0, nullptr, std::nullopt).has_value());
}

TEST(GraphicsUsagePaletteTest, RoleForSheetIdMatchesTable) {
  EXPECT_EQ(gfx::RoleForSheetId(0), gfx::SheetRole::kDungeonMain);
  EXPECT_EQ(gfx::RoleForSheetId(120), gfx::SheetRole::kSpriteAux1);
  EXPECT_EQ(gfx::RoleForSheetId(200), gfx::SheetRole::kHud);
  const auto dungeon = gfx::DefaultBindingFor(gfx::SheetRole::kDungeonMain);
  EXPECT_EQ(dungeon.palette_group_name, "dungeon_main");
}

TEST(GraphicsUsagePaletteTest, PaletteSelectionTracksHalfOffset) {
  GraphicsPaletteSelection low{"dungeon_main", 0, 3, 0};
  GraphicsPaletteSelection high{"dungeon_main", 0, 3, 8};
  EXPECT_EQ(low.half_offset, 0);
  EXPECT_EQ(high.half_offset, 8);
}

TEST(GraphicsUsagePaletteTest,
     PrecedencePrefersSheetAssociationsThenPaletteCatalogThenInventory) {
  const auto root =
      std::filesystem::temp_directory_path() /
      ("yaze_usage_pal_prec_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  std::filesystem::create_directories(root / "Data" / "graphics", ec);

  std::vector<uint16_t> pal_words(16, 0);
  pal_words[1] = 0x001F;  // Red in LOW half
  pal_words[9] = 0x03E0;  // Green in HIGH half
  WriteBgr555PalFile(root / "Data" / "graphics" / "custom_sheet.pal",
                     pal_words);

  const std::string assoc_json = R"json({
    "sheets": [
      {
        "sheet_id": "0xE0",
        "label": "Group Assoc",
        "default_palette": {
          "group": "global_sprites",
          "index": 0,
          "row": 2,
          "label": "Sprites Row 2"
        }
      },
      {
        "sheet_id": "0xE1",
        "label": "Custom Pal Assoc",
        "default_palette": {
          "pal_file": "Data/graphics/custom_sheet.pal",
          "row": 0,
          "half_offset": 8,
          "label": "Custom HIGH"
        }
      }
    ]
  })json";
  auto assoc_or = core::SheetAssociations::Parse(assoc_json, root);
  ASSERT_TRUE(assoc_or.ok()) << assoc_or.status();

  const std::string cat_json = R"json({
    "schema_version": 1,
    "game_id": "test_project",
    "entries": [
      {
        "key": "sprites.aux2",
        "name": "Sprite Aux 2 Entry",
        "group": "sprites_aux2",
        "index": 0,
        "world": "light_world",
        "use": "npcs",
        "description": "Aux 2 sprites",
        "provenance": "fixture",
        "ownership": "rom",
        "usages": [
          {
            "name": "Sheet E0 Catalog OverrideCandidate",
            "context": "NPC context",
            "use": "npcs",
            "obj_row": 0,
            "sprite_sheets": [1],
            "sheets": ["0xE0", "0xE2"],
            "source": "fixture"
          }
        ]
      }
    ]
  })json";
  auto cat_or = core::PaletteCatalog::Parse(cat_json);
  ASSERT_TRUE(cat_or.ok()) << cat_or.status();

  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  // Force inventory hint to sprites_aux1 on 0xE0 & 0xE2 & sprite sheet 0x74.
  inventory.sheets[0xE0].usage.spritesets = {1};
  inventory.sheets[0xE2].usage.ow_areas_static = {0};
  inventory.sheets[0x74].usage.ow_areas_static = {0};

  // 1. SheetAssociations ROM group wins over PaletteCatalog and Inventory.
  auto sel_e0 = ResolveUsageDefaultPalette(0xE0, &game_data, inventory,
                                           &*assoc_or, &*cat_or);
  ASSERT_TRUE(sel_e0.has_value());
  EXPECT_EQ(sel_e0->group, "global_sprites");
  EXPECT_EQ(sel_e0->palette, 0);
  EXPECT_EQ(sel_e0->row, 2);

  // 2. SheetAssociations custom 32-byte BGR555 .pal resolves into preview colors.
  auto sel_e1 = ResolveUsageDefaultPalette(0xE1, &game_data, inventory,
                                           &*assoc_or, &*cat_or);
  ASSERT_TRUE(sel_e1.has_value());
  EXPECT_TRUE(sel_e1->group.empty());
  EXPECT_EQ(sel_e1->half_offset, 8);
  EXPECT_EQ(sel_e1->label, "Custom HIGH");
  auto preview_e1 = ResolveGraphicsPreviewPalette(game_data, *sel_e1);
  ASSERT_TRUE(preview_e1.ok()) << preview_e1.status();
  ASSERT_GE(preview_e1->colors.size(), 8u);
  EXPECT_EQ(preview_e1->colors[1].snes(), 0x03E0);

  // 3. PaletteCatalog wins over Inventory via both direct `sheets` (0xE2) and
  //    `sprite_sheets + 0x73` (sheet 1 + 0x73 = 0x74).
  auto sel_e2 = ResolveUsageDefaultPalette(0xE2, &game_data, inventory,
                                           &*assoc_or, &*cat_or);
  ASSERT_TRUE(sel_e2.has_value());
  EXPECT_EQ(sel_e2->group, "sprites_aux2");

  auto sel_74 = ResolveUsageDefaultPalette(0x74, &game_data, inventory,
                                           &*assoc_or, &*cat_or);
  ASSERT_TRUE(sel_74.has_value());
  EXPECT_EQ(sel_74->group, "sprites_aux2");

  // 4. Without associations/catalog match, inventory wins over role fallback.
  auto sel_75 = ResolveUsageDefaultPalette(0x75, &game_data, inventory,
                                           &*assoc_or, &*cat_or);
  ASSERT_TRUE(sel_75.has_value());
  EXPECT_EQ(sel_75->group, "global_sprites");

  std::filesystem::remove_all(root, ec);
}

TEST(ProjectGraphicsAssetsPanelTest,
     DiscoversSiblingAndManifestCompanionPaletteFiles) {
  const auto root =
      std::filesystem::temp_directory_path() /
      ("yaze_companion_pal_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  std::filesystem::create_directories(root / "Masks" / "gfx", ec);
  std::filesystem::create_directories(root / "Data" / "graphics", ec);

  const auto bin_a = root / "Masks" / "gfx" / "form_a.4bpp";
  const auto pal_a = root / "Masks" / "gfx" / "form_a_yaze_palette.pal";
  const auto bin_b = root / "Masks" / "gfx" / "form_b.3bpp";
  const auto pal_b = root / "Masks" / "gfx" / "form_b.pal";
  const auto bin_c = root / "Masks" / "gfx" / "form_c.4bpp";
  const auto pal_c = root / "Data" / "graphics" / "form_c_custom.pal";
  for (const auto& p : {bin_a, bin_b, bin_c}) {
    std::ofstream out(p, std::ios::binary);
    out << std::string(128, '\0');
  }
  WriteBgr555PalFile(pal_a, std::vector<uint16_t>(16, 0x001F));
  WriteBgr555PalFile(pal_b, std::vector<uint16_t>(16, 0x03E0));
  WriteBgr555PalFile(pal_c, std::vector<uint16_t>(16, 0x7C00));

  const auto manifest_path = root / "Data" / "graphics" / "manifest.json";
  {
    std::ofstream out(manifest_path);
    out << R"json({
      "schema_version": 2,
      "assets": [{
        "id": "form_c",
        "yaze_4bpp_bin": "Masks/gfx/form_c.4bpp",
        "yaze_pal": "Data/graphics/form_c_custom.pal"
      }]
    })json";
  }

  project::YazeProject proj;
  proj.filepath = (root / "proj.yaze").string();
  proj.code_folder = ".";
  proj.graphics_sheets.custom_gfx_manifest = "Data/graphics/manifest.json";

  ExpectSamePalettePath(
      ProjectGraphicsAssetsPanel::DiscoverCompanionPalettePath(bin_a, &proj),
      pal_a);
  ExpectSamePalettePath(
      ProjectGraphicsAssetsPanel::DiscoverCompanionPalettePath(bin_b, &proj),
      pal_b);
  ExpectSamePalettePath(
      ProjectGraphicsAssetsPanel::DiscoverCompanionPalettePath(bin_c, &proj),
      pal_c);

  std::filesystem::remove_all(root, ec);
}

}  // namespace
}  // namespace yaze::editor
