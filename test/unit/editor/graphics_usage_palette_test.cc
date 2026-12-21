#include "app/editor/graphics/graphics_usage_palette.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/project_graphics_assets_panel.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "core/custom_gfx_manifest.h"
#include "core/palette_catalog.h"
#include "core/project.h"
#include "core/sheet_associations.h"
#include "gtest/gtest.h"
#include "zelda3/game_data.h"

#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/overworld/focused_palette_target.h"
#include "app/gui/automation/widget_id_registry.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {
class PaletteStripTestPeer {
 public:
  static void Draw(PixelEditorPanel& panel) { panel.DrawFocusedPalette(); }
  static auto Take(PixelEditorPanel& panel) {
    auto next = panel.pending_nav_;
    panel.pending_nav_.reset();
    return next;
  }
};
namespace {

TEST(GraphicsUsagePaletteTest, FocusedRowsWrapAndKeepTheirTargets) {
  auto* previous = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  struct Cleanup {
    ImGuiContext* context;
    ImGuiContext* previous;
    ~Cleanup() {
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::DestroyContext(context);
      ImGui::SetCurrentContext(previous);
    }
  } cleanup{context, previous};
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {1300, 900};
  io.DeltaTime = 1.f / 60.f;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  GraphicsEditorState state;
  auto& source = state.source_context.emplace();
  source.targets.emplace_back();
  source.pattern_width = source.pattern_height = 16;
  source.pattern_cells.emplace_back();
  source.resolved.surface = "overworld_map";
  source.render_preview = []() -> absl::StatusOr<usage_preview::PreviewImage> {
    return usage_preview::PreviewImage{};
  };
  source.navigate = [](const GraphicsNavRequest&) {
    return absl::OkStatus();
  };
  auto& view = source.palette_nav;
  view.available = view.dirty = true;
  view.saved = 2;
  view.shown = 6;
  view.scope = "Tile16 $697 shared by 45 placements on 12 maps (3 on this map)";
  PixelEditorPanel panel(&state, nullptr);
  ASSERT_TRUE(panel.FocusedTileEditActive());
  auto& registry = gui::WidgetIdRegistry::Instance();
  for (int colors : {8, 16}) {
    view.swatch_count = colors;
    for (float width : {192.f, 320.f, 480.f, 1100.f}) {
      SCOPED_TRACE(width);
      const auto frame = [&](ImVec2 mouse, bool down) {
        registry.Clear();
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({10, 10});
        ImGui::SetNextWindowSize({width, 520});
        ImGui::Begin("Focused palette", nullptr, ImGuiWindowFlags_NoDecoration);
        PaletteStripTestPeer::Draw(panel);
        const auto* window = ImGui::GetCurrentWindow();
        EXPECT_LE(window->DC.CursorMaxPos.x, window->WorkRect.Max.x + 1);
        ImGui::End();
        ImGui::Render();
      };
      frame({-10, -10}, false);
      frame({-10, -10}, false);
      const auto click = [&](const std::string& name,
                             GraphicsNavRequest::Kind kind, int row,
                             int delta = 0, bool enabled = true) {
        const auto widgets = registry.GetAllWidgets();
        const auto item =
            std::find_if(widgets.begin(), widgets.end(),
                         [&](const auto& w) { return w.second.label == name; });
        ASSERT_NE(item, widgets.end()) << name;
        const auto& b = item->second.bounds;
        ASSERT_TRUE(b.valid && item->second.visible);
        ASSERT_EQ(item->second.enabled, enabled);
        ASSERT_GE(b.min_x, 10);
        ASSERT_GE(b.min_y, 10);
        ASSERT_LE(b.max_y, 530);
        ASSERT_LE(b.max_x, 10 + width);
        ImVec2 at{(b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2};
        frame(at, false);
        frame(at, true);
        frame(at, false);
        auto next = PaletteStripTestPeer::Take(panel);
        ASSERT_EQ(next.has_value(), enabled) << name;
        if (!enabled)
          return;
        EXPECT_EQ(next->delta, delta);
        EXPECT_EQ(next->kind, kind);
        if (row >= 0)
          EXPECT_EQ(next->x, row);
      };
      using Kind = GraphicsNavRequest::Kind;
      for (int i = 0; i < 8; ++i)
        click("Palette row " + std::to_string(i), Kind::kSetPalette, i);
      click("Previous palette row", Kind::kStepPalette, -1, -1);
      click("Next palette row", Kind::kStepPalette, -1, 1);
      click("Cancel palette preview", Kind::kCancelPalette, -1);
      click("Apply palette row to quadrant", Kind::kApplyPalette, -1);
      view.dirty = false;
      view.shown = view.saved;
      frame({-10, -10}, false);
      click("Cancel palette preview", Kind::kCancelPalette, -1, 0, false);
      click("Apply palette row to quadrant", Kind::kApplyPalette, -1, 0, false);
      EXPECT_EQ(view.saved, 2);
      view.shown = 6;
      view.dirty = true;
    }
  }
}

TEST(GraphicsUsagePaletteTest, FocusedPaletteDetectsMovedSharedCells) {
  std::vector<std::vector<uint16_t>> grid(64, std::vector<uint16_t>(32));
  grid[31][31] = grid[32][0] = 17;
  const auto scan = [&]() {
    PalettePlacements result;
    result.cells.resize(2);
    for (int map : {0, 1})
      result.Include(grid, map, 0, 17);
    return result;
  };
  const auto reviewed = scan();
  EXPECT_EQ(reviewed.local, 1);
  EXPECT_EQ(reviewed.total, 2);
  EXPECT_EQ(reviewed.maps, 2);
  EXPECT_TRUE(reviewed.cells[0].test(1023));
  EXPECT_TRUE(reviewed.cells[1].test(0));
  grid[63][31] = 99;
  EXPECT_EQ(reviewed, scan());
  grid[32][0] = 0;
  EXPECT_NE(reviewed, scan());
  grid[63][31] = 17;
  EXPECT_EQ(reviewed.total, scan().total);
  EXPECT_EQ(reviewed.maps, scan().maps);
  EXPECT_NE(reviewed, scan());
  grid[32][0] = 17;
  EXPECT_NE(reviewed, scan());
  grid[63][31] = 0;
  EXPECT_EQ(reviewed, scan());
}

TEST(GraphicsUsagePaletteTest, FocusedApplyProtectsOnlyTheReviewedQuadrant) {
  const gfx::TileInfo part(0x153, 2, true, false, true);
  const gfx::Tile16 reviewed(part, part, part, part);
  EXPECT_FALSE(FocusedPaletteStillMatches(reviewed, reviewed, -1));
  EXPECT_FALSE(FocusedPaletteStillMatches(reviewed, reviewed, 4));
  for (int q = 0; q < 4; ++q) {
    EXPECT_TRUE(FocusedPaletteStillMatches(reviewed, reviewed, q));
    for (int changed = 0; changed < 4; ++changed) {
      for (int bit = 0; bit < 16; ++bit) {
        auto live = reviewed;
        auto& other = zelda3::MutableTile16QuadrantInfo(live, changed);
        other = gfx::WordToTileInfo(gfx::TileInfoToWord(part) ^ (1u << bit));
        EXPECT_EQ(FocusedPaletteStillMatches(reviewed, live, q), changed != q);
        if (changed == q)
          continue;
        const auto edited = WithOverworldQuadrantPalette(live, q, 7);
        EXPECT_EQ(zelda3::Tile16QuadrantInfo(edited, changed), other);
        EXPECT_EQ(zelda3::Tile16QuadrantInfo(edited, q).palette_, 7);
      }
    }
  }
}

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
  inventory.sheets[0x75].usage.ow_areas_sprite = {0};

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

// ---------------------------------------------------------------------------
// Per-sheet default palette resolution: catalog row semantics, bounded
// spriteset translation, consumer-aware fallbacks, authored-row preservation.
// ---------------------------------------------------------------------------

std::string CatalogUsageJson(const std::string& name, int obj_row,
                             const std::string& sprite_sheets,
                             const std::string& sheets) {
  return R"json({"name":")json" + name +
         R"json(","context":"ctx","use":"npcs","obj_row":)json" +
         std::to_string(obj_row) + R"json(,"sprite_sheets":[)json" +
         sprite_sheets + R"json(],"sheets":[)json" + sheets +
         R"json(],"source":"fixture"})json";
}

std::string CatalogEntryJson(const std::string& key, const std::string& group,
                             int index, const std::string& usages) {
  return R"json({"key":")json" + key + R"json(","name":")json" + key +
         R"json(","group":")json" + group + R"json(","index":)json" +
         std::to_string(index) +
         R"json(,"world":"light_world","use":"npcs","description":"d","provenance":"fixture","ownership":"rom","usages":[)json" +
         usages + "]}";
}

absl::StatusOr<core::PaletteCatalog> ParseCatalogEntries(
    const std::vector<std::string>& entries) {
  std::string joined;
  for (size_t i = 0; i < entries.size(); ++i) {
    joined += (i == 0 ? "" : ",") + entries[i];
  }
  return core::PaletteCatalog::Parse(
      R"json({"schema_version":1,"game_id":"t","entries":[)json" + joined +
      "]}");
}

absl::StatusOr<core::SheetAssociations> ParseAssociation(
    const std::string& sheet_id, const std::string& default_palette_json) {
  return core::SheetAssociations::Parse(
      R"json({"sheets":[{"sheet_id":")json" + sheet_id +
          R"json(","label":"Assoc","default_palette":)json" +
          default_palette_json + "}]}",
      std::filesystem::temp_directory_path());
}

TEST(GraphicsUsageDefaultsTest,
     CatalogObjRowIsHardwareObjNumberForGlobalSprites) {
  // Impa loads into OBJ4, Zora into OBJ2. The shared bank is OBJ1..OBJ4 =
  // rows 0..3, so these are rows 3 and 1 (not "row 0 because 4 is too big" and
  // not OBJ3).
  auto catalog = ParseCatalogEntries(
      {CatalogEntryJson("sprites.global", "global_sprites", 0,
                        CatalogUsageJson("Impa", 4, "100", "") + "," +
                            CatalogUsageJson("Zora", 2, "89", ""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  const auto impa = ResolveUsageDefaultPaletteDetailed(
      0x64 + 0x73, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(impa.has_value());
  EXPECT_EQ(impa->source, UsageDefaultSource::kPaletteCatalog);
  EXPECT_EQ(impa->selection.group, "global_sprites");
  EXPECT_EQ(impa->selection.row, 3);
  EXPECT_EQ(impa->selection.label, "Impa");

  const auto zora = ResolveUsageDefaultPalette(
      0x59 + 0x73, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(zora.has_value());
  EXPECT_EQ(zora->group, "global_sprites");
  EXPECT_EQ(zora->row, 1);
}

TEST(GraphicsUsageDefaultsTest, CatalogSingleRowBanksUseRowZeroForAnyObjSlot) {
  auto catalog = ParseCatalogEntries(
      {CatalogEntryJson("sprites.aux3", "sprites_aux3", 0,
                        CatalogUsageJson("Windmill Guy", 3, "56", "")),
       CatalogEntryJson("sprites.aux2", "sprites_aux2", 0,
                        CatalogUsageJson("Aux2 OBJ6", 6, "", "\"0xE4\""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  const auto windmill = ResolveUsageDefaultPalette(
      0x38 + 0x73, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(windmill.has_value());
  EXPECT_EQ(windmill->group, "sprites_aux3");
  EXPECT_EQ(windmill->row, 0);

  const auto aux2 = ResolveUsageDefaultPalette(0xE4, &game_data, std::nullopt,
                                               nullptr, &*catalog);
  ASSERT_TRUE(aux2.has_value());
  EXPECT_EQ(aux2->group, "sprites_aux2");
  EXPECT_EQ(aux2->row, 0);
}

TEST(GraphicsUsageDefaultsTest, HudSpriteSheetsNumberIsADirectSheetId) {
  // HUD usages write their 2bpp sheet id (107 = $6B) in `sprite_sheets`; it is
  // not a spriteset value, so it must not also claim expanded sheet $E6.
  auto catalog = ParseCatalogEntries({CatalogEntryJson(
      "hud.main", "hud", 0, CatalogUsageJson("HUD sheet", 0, "107", ""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  const auto hud = ResolveUsageDefaultPaletteDetailed(
      0x6B, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(hud.has_value());
  EXPECT_EQ(hud->source, UsageDefaultSource::kPaletteCatalog);
  EXPECT_EQ(hud->selection.group, "hud");
  EXPECT_EQ(hud->selection.row, 0);

  const auto expanded = ResolveUsageDefaultPaletteDetailed(
      0xE6, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(expanded.has_value());
  EXPECT_NE(expanded->source, UsageDefaultSource::kPaletteCatalog);
}

TEST(GraphicsUsageDefaultsTest,
     SpritesetValuesTranslateOnlyInsideSpriteWindow) {
  // Values >= 0x67 are not spriteset values (the catalog allows up to $6B):
  // 107 + 0x73 = 0xE6 is an expanded sheet and 103 + 0x73 = 0xDA is the first
  // 2bpp sheet after the window.
  auto catalog = ParseCatalogEntries(
      {CatalogEntryJson("sprites.aux1", "sprites_aux1", 0,
                        CatalogUsageJson("Late", 0, "107,103,5", ""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  const auto expanded = ResolveUsageDefaultPaletteDetailed(
      0xE6, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(expanded.has_value());
  EXPECT_NE(expanded->source, UsageDefaultSource::kPaletteCatalog);

  const auto past_window = ResolveUsageDefaultPaletteDetailed(
      0xDA, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(past_window.has_value());
  EXPECT_NE(past_window->source, UsageDefaultSource::kPaletteCatalog);

  const auto inside = ResolveUsageDefaultPaletteDetailed(
      0x73 + 5, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(inside.has_value());
  EXPECT_EQ(inside->source, UsageDefaultSource::kPaletteCatalog);
  EXPECT_EQ(inside->selection.group, "sprites_aux1");
}

TEST(GraphicsUsageDefaultsTest, DirectSheetClaimBeatsSpritesetDerivedClaim) {
  auto catalog = ParseCatalogEntries(
      {CatalogEntryJson("a", "sprites_aux1", 0,
                        CatalogUsageJson("Derived", 0, "1", "")),
       CatalogEntryJson("b", "sprites_aux2", 0,
                        CatalogUsageJson("Direct", 0, "", "\"0x74\""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  const auto sel = ResolveUsageDefaultPalette(0x74, &game_data, std::nullopt,
                                              nullptr, &*catalog);
  ASSERT_TRUE(sel.has_value());
  EXPECT_EQ(sel->group, "sprites_aux2");
  EXPECT_EQ(sel->label, "Direct");
}

TEST(GraphicsUsageDefaultsTest, AmbiguousCatalogTargetsFollowRealConsumer) {
  // Sheet $80 is claimed by a sprite bank and an overworld bank.
  auto catalog = ParseCatalogEntries(
      {CatalogEntryJson("spr", "sprites_aux1", 0,
                        CatalogUsageJson("As sprite", 0, "", "\"0x80\"")),
       CatalogEntryJson("ow", "ow_aux", 0,
                        CatalogUsageJson("As terrain", 0, "", "\"0x80\""))});
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // No consumer evidence: deterministic, first catalog entry; ambiguity shown.
  const auto blind = ResolveUsageDefaultPaletteDetailed(
      0x80, &game_data, std::nullopt, nullptr, &*catalog);
  ASSERT_TRUE(blind.has_value());
  EXPECT_EQ(blind->selection.group, "sprites_aux1");
  EXPECT_EQ(blind->catalog_candidates, 2);

  // Real consumer is an overworld background slot: the matching bank wins.
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x80].usage.ow_areas_static = {5};
  inventory.overworld_areas[5].static_graphics[2] = 0x80;
  const auto informed = ResolveUsageDefaultPaletteDetailed(
      0x80, &game_data, inventory, nullptr, &*catalog);
  ASSERT_TRUE(informed.has_value());
  EXPECT_EQ(informed->source, UsageDefaultSource::kPaletteCatalog);
  EXPECT_EQ(informed->selection.group, "ow_aux");
  EXPECT_EQ(informed->selection.label, "As terrain");
}

TEST(GraphicsUsageDefaultsTest, AuthoredRowOutsideMultiRowPaletteIsNotRowZero) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // Row 9 does not exist in the 4-row global_sprites bank: skip the authored
  // pick instead of showing row 0 under the authored label.
  auto bad = ParseAssociation(
      "0xE0",
      R"json({"group":"global_sprites","index":0,"row":9,"label":"Bad Row"})json");
  ASSERT_TRUE(bad.ok()) << bad.status();
  const auto bad_sel = ResolveUsageDefaultPaletteDetailed(
      0xE0, &game_data, std::nullopt, &*bad, nullptr);
  ASSERT_TRUE(bad_sel.has_value());
  EXPECT_NE(bad_sel->source, UsageDefaultSource::kProjectAssociation);
  EXPECT_NE(bad_sel->selection.label, "Bad Row");

  // A single-row bank only has row 0, so any authored row means row 0.
  auto single = ParseAssociation(
      "0xE1",
      R"json({"group":"sprites_aux2","index":0,"row":5,"label":"Single"})json");
  ASSERT_TRUE(single.ok()) << single.status();
  const auto single_sel = ResolveUsageDefaultPaletteDetailed(
      0xE1, &game_data, std::nullopt, &*single, nullptr);
  ASSERT_TRUE(single_sel.has_value());
  EXPECT_EQ(single_sel->source, UsageDefaultSource::kProjectAssociation);
  EXPECT_EQ(single_sel->selection.group, "sprites_aux2");
  EXPECT_EQ(single_sel->selection.row, 0);
  EXPECT_EQ(single_sel->selection.label, "Single");
}

TEST(GraphicsUsageDefaultsTest, AuthoredHighHalfAndRowSurviveResolution) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);
  auto assoc = ParseAssociation(
      "0x05",
      R"json({"group":"dungeon_main","index":0,"row":3,"half_offset":8,"label":"Dungeon HIGH"})json");
  ASSERT_TRUE(assoc.ok()) << assoc.status();

  // Even with inventory that says "sprite" the authored row decides.
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x05].usage.spritesets = {1};
  const auto sel = ResolveUsageDefaultPaletteDetailed(
      0x05, &game_data, inventory, &*assoc, nullptr);
  ASSERT_TRUE(sel.has_value());
  EXPECT_EQ(sel->source, UsageDefaultSource::kProjectAssociation);
  EXPECT_EQ(sel->selection.group, "dungeon_main");
  EXPECT_EQ(sel->selection.row, 3);
  EXPECT_EQ(sel->selection.half_offset, 8);
  EXPECT_EQ(sel->selection.label, "Dungeon HIGH");
  EXPECT_TRUE(ResolveGraphicsPreviewPalette(game_data, sel->selection).ok());
}

TEST(GraphicsUsageDefaultsTest,
     MixedUsageFollowsDominantConsumerNotSpriteGroup) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // Sheet $30 is loaded as a background in three areas and as a sprite sheet
  // in one: it must not be shown with the generic sprite palette.
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x30].usage.ow_areas_static = {1, 2, 3};
  inventory.sheets[0x30].usage.ow_areas_sprite = {9};
  for (int area : {1, 2, 3}) {
    inventory.overworld_areas[area].static_graphics[1] = 0x30;
  }
  const auto mixed = ResolveUsageDefaultPaletteDetailed(
      0x30, &game_data, inventory, nullptr, nullptr);
  ASSERT_TRUE(mixed.has_value());
  EXPECT_EQ(mixed->source, UsageDefaultSource::kConsumerUsage);
  EXPECT_TRUE(mixed->mixed_usage);
  EXPECT_FALSE(mixed->note.empty());
  EXPECT_NE(mixed->selection.group, "sprites_aux1");
  EXPECT_NE(mixed->selection.group, "global_sprites");
  EXPECT_TRUE(mixed->selection.group == "ow_main" ||
              mixed->selection.group == "ow_aux")
      << mixed->selection.group;
}

TEST(GraphicsUsageDefaultsTest, StaticSpriteSlotsAreNotBackgroundUsage) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // $90 appears in static slot 9 of an area: that slot holds sprite graphics.
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x90].usage.ow_areas_static = {4};
  inventory.sheets[0x90].usage.spritesets = {2, 3};
  inventory.sheets[0x90].usage.ow_areas_sprite = {4};
  inventory.overworld_areas[4].static_graphics[9] = 0x90;
  const auto sel = ResolveUsageDefaultPaletteDetailed(
      0x90, &game_data, inventory, nullptr, nullptr);
  ASSERT_TRUE(sel.has_value());
  EXPECT_EQ(sel->source, UsageDefaultSource::kConsumerUsage);
  EXPECT_FALSE(sel->mixed_usage);
  EXPECT_EQ(sel->selection.group, "global_sprites");
}

TEST(GraphicsUsageDefaultsTest, EqualConsumersPreferNativeRange) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // One background area vs one sprite area for a sheet in the sprite window:
  // sprite. The same evidence on a terrain-range sheet: background.
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x90].usage.ow_areas_static = {1};
  inventory.sheets[0x90].usage.ow_areas_sprite = {9};
  inventory.overworld_areas[1].static_graphics[0] = 0x90;
  inventory.sheets[0x30].usage.ow_areas_static = {1};
  inventory.sheets[0x30].usage.ow_areas_sprite = {9};
  inventory.overworld_areas[1].static_graphics[1] = 0x30;

  const auto in_window = ResolveUsageDefaultPaletteDetailed(
      0x90, &game_data, inventory, nullptr, nullptr);
  ASSERT_TRUE(in_window.has_value());
  EXPECT_TRUE(in_window->mixed_usage);
  EXPECT_EQ(in_window->selection.group, "global_sprites");

  const auto terrain = ResolveUsageDefaultPaletteDetailed(
      0x30, &game_data, inventory, nullptr, nullptr);
  ASSERT_TRUE(terrain.has_value());
  EXPECT_TRUE(terrain->mixed_usage);
  EXPECT_NE(terrain->selection.group, "sprites_aux1");
}

TEST(GraphicsUsageDefaultsTest, SpritesetRowsOnlyCountWhenNoScanDisprovesThem) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);

  // Table rows alone (nothing scanned) are the only evidence available.
  zelda3::GfxSheetInventory unscanned;
  unscanned.sheets.resize(256);
  unscanned.sheets[0x30].usage.spritesets = {1};
  const auto weak = ResolveUsageDefaultPaletteDetailed(
      0x30, &game_data, unscanned, nullptr, nullptr);
  ASSERT_TRUE(weak.has_value());
  EXPECT_EQ(weak->source, UsageDefaultSource::kConsumerUsage);
  EXPECT_EQ(weak->selection.group, "global_sprites");

  // Once areas were scanned and none loads it as a sprite, the table row is
  // not a consumer.
  zelda3::GfxSheetInventory scanned = unscanned;
  scanned.overworld_areas[1].static_graphics[0] = 0x31;
  const auto strong = ResolveUsageDefaultPaletteDetailed(
      0x30, &game_data, scanned, nullptr, nullptr);
  ASSERT_TRUE(strong.has_value());
  EXPECT_NE(strong->source, UsageDefaultSource::kConsumerUsage);
}

TEST(GraphicsUsageDefaultsTest, DungeonBlocksetSheetUsesDungeonMain) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(256);
  inventory.sheets[0x05].usage.main_blocksets = {3};
  const auto sel = ResolveUsageDefaultPaletteDetailed(
      0x05, &game_data, inventory, nullptr, nullptr);
  ASSERT_TRUE(sel.has_value());
  EXPECT_EQ(sel->source, UsageDefaultSource::kConsumerUsage);
  EXPECT_EQ(sel->selection.group, "dungeon_main");
}

TEST(GraphicsUsageDefaultsTest, TwoBppSheetsStayOnHudWithoutProjectData) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);
  const auto sel = ResolveUsageDefaultPaletteDetailed(
      0xDA, &game_data, std::nullopt, nullptr, nullptr);
  ASSERT_TRUE(sel.has_value());
  EXPECT_EQ(sel->source, UsageDefaultSource::kStructural2bpp);
  EXPECT_EQ(sel->selection.group, "hud");
}

TEST(GraphicsUsageDefaultsTest, ApplyKeepsExplicitPreviewsAndBrowserChoice) {
  zelda3::GameData game_data;
  PopulateMinimalGameDataPalettes(game_data);
  auto assoc = ParseAssociation(
      "0xE0",
      R"json({"group":"global_sprites","index":0,"row":2,"label":"Authored"})json");
  ASSERT_TRUE(assoc.ok()) << assoc.status();

  // An explicit per-sheet preview (here a HIGH-half pick) is never replaced.
  GraphicsEditorState state;
  state.game_data = &game_data;
  GraphicsPaletteSelection explicit_pick{"dungeon_main", 0, 1, 8};
  explicit_pick.label = "Manual";
  state.preview_palettes[0xE0] = explicit_pick;
  EXPECT_TRUE(ApplyUsageDefaultPaletteIfNeeded(state, 0xE0, std::nullopt,
                                               &*assoc, nullptr)
                  .ok());
  const auto* kept = state.PreviewPalette(0xE0);
  ASSERT_NE(kept, nullptr);
  EXPECT_EQ(kept->group, "dungeon_main");
  EXPECT_EQ(kept->row, 1);
  EXPECT_EQ(kept->half_offset, 8);
  EXPECT_EQ(kept->label, "Manual");

  // A browser-wide manual choice also suppresses seeding other sheets.
  state.browser_palette = explicit_pick;
  EXPECT_TRUE(ApplyUsageDefaultPaletteIfNeeded(state, 0xE1, std::nullopt,
                                               &*assoc, nullptr)
                  .ok());
  EXPECT_EQ(state.PreviewPalette(0xE1), nullptr);
  ASSERT_TRUE(state.browser_palette.has_value());
  EXPECT_EQ(state.browser_palette->label, "Manual");
}

}  // namespace
}  // namespace yaze::editor
