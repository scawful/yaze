#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/gfx_group_editor.h"
#include "app/editor/graphics/gfx_group_workspace_state.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/link_sprite_panel.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/graphics/sheet_browser_panel.h"
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/canvas/overworld_collision_overlay.h"
#include "app/editor/overworld/surface_tile_usage.h"
#include "app/editor/overworld/surface_binding.h"
#include "app/editor/overworld/surface_canvas_controls.h"
#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/graphics_preview.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

class OverworldGraphicsContextTest : public ::testing::Test {
 protected:
  void SetUp() override {
    data_.graphics_buffer.assign(zelda3::GraphicsSheetStore::kSheetCount * 4096,
                                 0);
    std::vector<gfx::SnesColor> colors;
    colors.reserve(256);
    for (int i = 0; i < 256; ++i) {
      colors.emplace_back(static_cast<uint8_t>((i & 7) * 8),
                          static_cast<uint8_t>(((i >> 3) & 7) * 8),
                          static_cast<uint8_t>(((i >> 6) & 3) * 16));
    }
    *map_.mutable_current_palette() = gfx::SnesPalette(colors);
    map_.SetParent(0x82);  // A special-world child uses its resolved colors.
    for (int slot = 0; slot < 8; ++slot) {
      *map_.mutable_static_graphics(slot) = 0x10 + slot;
    }
  }

  gfx::Tile16 Tile(int tile8, int palette) const {
    const gfx::TileInfo info(tile8, palette, false, false, false);
    return gfx::Tile16(info, info, info, info);
  }

  zelda3::GameData data_;
  zelda3::OverworldMap map_;
};

TEST_F(OverworldGraphicsContextTest, StagedLayerRepeatsFlippedTileWithoutWriting) {
  map_.SetGameData(&data_);
  map_.mutable_current_graphics()->assign(65536, 0);
  const auto background = Tile(64, 1);
  auto glyph = Tile(64 + 19, 2).tile0_;
  glyph.horizontal_mirror_ = true;
  glyph.vertical_mirror_ = true;
  std::vector<gfx::Tile16> defs{background, gfx::Tile16(
      glyph, background.tile0_, background.tile0_, background.tile0_)};
  MinishTerrain pages;
  MinishTerrain::Page page;
  page.tiles[0] = page.tiles[1023] = 1;
  pages.Create(page);
  const auto layer = plan_art::BindMinishPage(pages, map_, defs);
  ASSERT_TRUE(layer.ok()) << layer.status();
  auto context = MakeMinishGraphicsContext(
      map_, defs[1], pages.map_id(), 1, 0, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  auto target = context->targets.front();
  const auto original = map_.current_graphics();
  const auto saved = pages.Serialize();
  std::map<uint16_t, std::vector<uint8_t>> staged;
  auto& pixels = staged[target.sheet_id];
  pixels.assign(4096, 0);
  pixels[8 * 128 + 3 * 8] = 5;
  auto run = [&] {
    auto copy = std::make_unique<zelda3::OverworldMap>(map_);
    return surface_usage::StageLayer(*copy, defs, *layer, target, staged);
  };
  const auto image = run();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->pixels[7 * 512 + 7], 37);
  EXPECT_EQ(image->pixels[503 * 512 + 503], 37);
  EXPECT_EQ(image->pixels[0], 32);
  EXPECT_EQ(image->pixels[16], 16);
  EXPECT_EQ(std::count(image->pixels.begin(), image->pixels.end(), 37), 2);
  pixels[8 * 128 + 3 * 8] = 8;
  EXPECT_FALSE(run().ok());
  pixels.pop_back();
  EXPECT_FALSE(run().ok());
  EXPECT_EQ(map_.current_graphics(), original);
  EXPECT_EQ(pages.Serialize(), saved);
}

TEST_F(OverworldGraphicsContextTest, CountRenderedUsesIncludingRepeatedFlips) {
  map_.SetGameData(&data_);
  std::vector<gfx::Tile16> defs{Tile(64 + 2, 1), Tile(64 + 3, 2)};
  auto mirrored = defs[1].tile0_;
  mirrored.horizontal_mirror_ = true;
  defs.emplace_back(mirrored, defs[0].tile0_, defs[0].tile0_, mirrored);
  std::vector<int> cells(1024);
  cells[33] = 2;
  cells[991] = 1;
  const auto count = [&] {
    return surface_usage::Count(map_, defs, cells, 0x11, 3, false);
  };
  EXPECT_EQ(count().count, 6);
  EXPECT_EQ(count().first, 33);
  *map_.mutable_static_graphics(1) = 0x12;
  EXPECT_EQ(count().count, 0);
  *map_.mutable_static_graphics(1) = 0x11;
  cells[33] = -1;
  EXPECT_EQ(count().count, 4);
  EXPECT_GT(count().unknown, 0);
  cells.pop_back();
  EXPECT_EQ(count().count, 0);
  EXPECT_GT(count().unknown, 0);
}

TEST_F(OverworldGraphicsContextTest, UsageFollowsSourcePathAcrossWorlds) {
  using World = zelda3::GfxSheetWindowWorld;
  using Source = core::GfxSheetSource;
  using surface_usage::SourceWorlds;
  Source::Plan plan;
  auto& rows = plan.world_sheets;
  rows[{0, 0xe4}].path = rows[{2, 0xe4}].path = "docks.txt";
  rows[{0, 0xfa}].path = rows[{1, 0xfa}].path = rows[{3, 0xfa}].path =
      "three.txt";
  rows[{0, 0xfc}].path = "light.txt";
  rows[{3, 0xfc}].path = "rooms.txt";
  rows[{4, 0xfc}].path = "glacier.txt";
  rows[{1, 0xef}].path = "docks.txt";
  std::optional<Source> source(std::in_place);
  source->Commit(plan, {});
  const SourceWorlds docks(source, 0xe4, World::kLightWorld);
  EXPECT_TRUE(docks.Includes(World::kSpecialWorld));
  EXPECT_FALSE(docks.Includes(World::kDarkWorld));
  EXPECT_FALSE(docks.Includes(std::nullopt));
  EXPECT_NE(docks.Warning().find("Special World"), std::string::npos);
  EXPECT_NE(docks.Warning().find("$EF"), std::string::npos);
  const SourceWorlds three(source, 0xfa, World::kDarkWorld);
  EXPECT_TRUE(three.Includes(World::kLightWorld));
  EXPECT_TRUE(three.Includes(World::kDungeon));
  EXPECT_FALSE(three.Includes(World::kMinish));
  EXPECT_NE(three.Warning().find("Dungeon"), std::string::npos);
  const SourceWorlds ice(source, 0xfc, World::kMinish);
  EXPECT_TRUE(ice.Includes(World::kMinish));
  EXPECT_FALSE(ice.Includes(World::kDungeon));
  EXPECT_FALSE(ice.Includes(World::kLightWorld));
  EXPECT_TRUE(ice.Warning().empty());
  rows[{2, 0xe4}].path = "separate.txt";
  source->Commit(std::move(plan), {});
  EXPECT_FALSE(SourceWorlds(source, 0xe4, World::kLightWorld)
                   .Includes(World::kSpecialWorld));
  EXPECT_TRUE(SourceWorlds(source, 0xe4, std::nullopt).Includes(std::nullopt));
  EXPECT_FALSE(SourceWorlds(std::nullopt, 0xe4, World::kLightWorld)
                   .Includes(World::kSpecialWorld));
}

TEST_F(OverworldGraphicsContextTest, SheetUsersRespectWorldSelect) {
  using World = zelda3::GfxSheetWindowWorld;
  const int host = 6;
  ASSERT_NE(data_.OverworldMapWindowWorld(host), World::kDarkWorld);
  auto& layout = data_.gfx_sheet_window.emplace();
  layout.version = zelda3::kGfxSheetWindowVersion2;
  layout.overworld_worlds[host] = static_cast<uint8_t>(World::kDarkWorld);
  EXPECT_EQ(data_.OverworldMapWindowWorld(host), World::kDarkWorld);
  EXPECT_NE(data_.OverworldMapWindowWorld(host),
            zelda3::WindowWorldForOverworldMap(host));
}

TEST_F(OverworldGraphicsContextTest, SnowSourceFollowsProjectTableAndSelector) {
  const zelda3::FlySymbolLookup symbols = [](std::string_view name)
      -> std::optional<uint32_t> {
    if (name == "Oracle_Weather_AmbientEligible") return 0x808070;
    if (name == "Oracle_Weather_AmbientEligible_no") return 0x80808a;
    if (name == "Oracle_Weather_BiomeClass") return 0x808000;
    if (name == "Oracle_Weather_BiomeClassEnd") return 0x808010;
    if (name == "Oracle_Weather_IsAmbientSnowHere") return 0x808020;
    if (name == "Oracle_Weather_IsAmbientSnowHere_no") return 0x808043;
    if (name == "Oracle_Weather_CarryClearIfRain_check_ambient") return 0x808050;
    if (name == "Oracle_Weather_CarryClearIfRain_not_rain") return 0x808064;
    return std::nullopt;
  };
  std::vector<uint8_t> bytes(138, 0);
  const uint8_t gate[] = {0xa5, 0x8a, 0xc9, 16, 0xb0, 16};
  std::copy_n(gate, sizeof(gate), bytes.begin() + 0x70 + 4);
  bytes[0x20 + 12] = 0x20;
  bytes[0x20 + 13] = 0x70;
  bytes[0x20 + 14] = 0x80;
  bytes[11] = 7;
  const uint8_t rule[] = {0xc9, 1, 0x90, 10, 0xa6, 0x8a, 0xbf, 0, 0x80,
                          0x80, 0xc9, 7, 0xf0, 2};
  const uint8_t choice[] = {0x20, 0x20, 0x80, 0x90, 10, 0xc2, 0x10, 0x7a,
                            0xfa, 0xa2, 0x91, 0, 0x28, 0x38, 0x6b};
  std::copy_n(rule, sizeof(rule), bytes.begin() + 0x20 + 21);
  std::copy_n(choice, sizeof(choice), bytes.begin() + 0x50 + 5);
  auto resolve = [&](int host) {
    return plan_art::ResolveSnowSource(symbols, bytes, host);
  };
  ASSERT_TRUE(resolve(11));
  EXPECT_EQ(resolve(11)->id, 0x91);
  EXPECT_EQ(resolve(11)->tier, 1);
  EXPECT_FALSE(resolve(5));
  EXPECT_FALSE(resolve(16));
  EXPECT_FALSE(resolve(-1));
  std::swap(bytes[11], bytes[13]);
  bytes[0x50 + 15] = 0x92;
  EXPECT_FALSE(resolve(11));
  ASSERT_TRUE(resolve(13));
  EXPECT_EQ(resolve(13)->id, 0x92);
  bytes[0x20 + 28] ^= 1;
  EXPECT_FALSE(resolve(13));
  bytes[0x20 + 28] ^= 1;
  bytes[0x70 + 7]++;
  EXPECT_FALSE(resolve(13));
  bytes[0x70 + 7]--;
  bytes.pop_back();
  EXPECT_FALSE(resolve(13));
}

TEST_F(OverworldGraphicsContextTest, LegacyCellsUseSharedScreenOffsets) {
  zelda3::OverworldBlockset grid(256, std::vector<uint16_t>(256));
  for (int x = 0; x < 256; ++x)
    for (int y = 0; y < 256; ++y)
      grid[x][y] = y * 256 + x;
  const auto before = grid;
  for (int id = 0; id < 192; ++id) {
    const int screen = zelda3::SubscreenOverlayScreen(id);
    const auto cells = plan_art::LegacyCells(0, id, 192, grid);
    ASSERT_EQ(cells.ok(), screen >= 0);
    if (screen < 0)
      continue;
    for (int i = 0; i < 1024; ++i)
      EXPECT_EQ((*cells)[i], grid[(id % 8) * 32 + i % 32]
                                 [((id / 8) % 8) * 32 + i / 32]);
    EXPECT_FALSE(plan_art::LegacyCells(id, id, 192, grid).ok());
    EXPECT_FALSE(plan_art::LegacyCells(0, id, id, grid).ok());
  }
  EXPECT_EQ(grid, before);
  const int screen = zelda3::kSpecialWorldMapIdStart;
  grid[31].resize(31);
  EXPECT_FALSE(plan_art::LegacyCells(0, screen, 192, grid).ok());
  grid.resize(31);
  EXPECT_FALSE(plan_art::LegacyCells(0, screen, 192, grid).ok());
}

TEST_F(OverworldGraphicsContextTest, SubscreenUsesHostSlotEvenForSameNumber) {
  map_.SetGameData(&data_);

  for (int q = 0; q < 4; ++q) {
    auto info = Tile(64 + 13, 2).tile0_;
    info.horizontal_mirror_ = q & 1;
    info.vertical_mirror_ = (q >> 1) & 1;
    const gfx::Tile16 tile(info, info, info, info);
    const auto result = MakeSubscreenGraphicsContext(
        map_, tile, map_.index(), q >= 2, 7, q, &data_);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->resolved.surface, "relocated");
    ASSERT_EQ(result->targets.size(), 1u);
    EXPECT_EQ(result->targets.front().sheet_id, 0x11);
    EXPECT_EQ(result->targets.front().tile_index, 13);
    EXPECT_EQ(result->targets.front().source_orientation_mask, 1 << q);
  }
  auto tile = Tile(64 + 13, 2);
  tile.tile1_.vertical_mirror_ = true;
  EXPECT_FALSE(MakeSubscreenGraphicsContext(
      map_, tile, 1, false, 7, 1, &data_).ok());
  EXPECT_FALSE(MakeSubscreenGraphicsContext(
      map_, tile, 0xff, false, 7, 0, &data_).ok());
  EXPECT_FALSE(MakeSubscreenGraphicsContext(
      map_, tile, 1, false, 7, 4, &data_).ok());
}

TEST_F(OverworldGraphicsContextTest, MinishUsesPageSlotAndPaletteNotDonor) {
  map_.SetGameData(&data_);
  for (const int slot : {1, 3}) {
    const int page = zelda3::kMinishFirstArea + slot;
    const auto tile = Tile(slot * 64 + 17, 3);
    const auto context =
        MakeMinishGraphicsContext(map_, tile, page, 4, 2, &data_);
    ASSERT_TRUE(context.ok()) << context.status();
    EXPECT_EQ(context->resolved.id, page);
    ASSERT_EQ(context->targets.size(), 1u);
    const auto& target = context->targets.front();
    EXPECT_EQ(target.sheet_id, 0x10 + slot);
    EXPECT_EQ(target.tile_index, 17);
    EXPECT_EQ(target.palette[3].snes(),
              map_.current_palette()[3 * 16 + (slot == 3 ? 8 : 0) + 3].snes());
    EXPECT_FALSE(MakeMinishGraphicsContext(map_, tile, 0, 4, 2, &data_).ok());
    EXPECT_FALSE(MakeMinishGraphicsContext(map_, tile, page, 4, 4, &data_).ok());
    *map_.mutable_static_graphics(slot) = 0;
    EXPECT_FALSE(MakeMinishGraphicsContext(map_, tile, page, 4, 2, &data_).ok());
  }
}

TEST_F(OverworldGraphicsContextTest, SubscreenPickRetainsOnlyPixelEdits) {
  using Kind = plan_art::Surface::Kind;
  map_.mutable_current_graphics()->assign(65536, 1);
  for (auto kind : {Kind::kRelocated, Kind::kLegacy}) {
    std::vector<gfx::Tile16> tiles{Tile(64, 2), Tile(65, 3)};
    plan_art::SurfacePlane before{{kind, 3, 0x94, kind == Kind::kLegacy,
                                   false, {}}, std::vector<int>(1024), -1, {}};
    before.tiles.back() = 1;
    std::string assignment;
    auto bind = [&](plan_art::SurfacePlane& plane) {
      plane.sheets.clear();
      return plan_art::BindRenderedSource(plane, map_, tiles,
                                          {{"parent", map_.parent()}}, &assignment);
    };
    ASSERT_TRUE(bind(before).ok());
    const auto initial = assignment;
    plan_art::SubscreenPick pick{before.target, 1023, 3, assignment};
    auto next = before;
    (*map_.mutable_current_graphics())[4096] ^= 1;
    ASSERT_TRUE(bind(next).ok());
    ASSERT_NE(next.target, before.target);
    ASSERT_EQ(assignment, initial);
    ASSERT_TRUE(pick.Refresh(next, assignment));
    EXPECT_EQ(pick.target, next.target);
    const plan_art::SubscreenPick opened{before.target, 1023, 3, initial};
    EXPECT_TRUE(pick.SameSelection(opened));
    auto changed = pick;
    changed.cell = 1022;
    EXPECT_FALSE(changed.SameSelection(opened));
    changed = pick;
    changed.quadrant = 2;
    EXPECT_FALSE(changed.SameSelection(opened));
    changed = pick;
    changed.target.background = !changed.target.background;
    EXPECT_FALSE(changed.SameSelection(opened));
    changed = pick;
    changed.assignment.clear();
    EXPECT_FALSE(changed.SameSelection(opened));
    EXPECT_EQ(pick.cell, 1023);
    EXPECT_EQ(pick.quadrant, 3);
    plan_art::Placement old;
    old.width = old.height = 1;
    EXPECT_FALSE(next.Capture(before.target, old).ok());
    const auto accepted = pick.target;
    EXPECT_FALSE(pick.Refresh(next, ""));
    next.target.background = !next.target.background;
    EXPECT_FALSE(pick.Refresh(next, assignment));
    next.target = accepted;
    next.target.source++;
    EXPECT_FALSE(pick.Refresh(next, assignment));
    next.target = accepted;
    tiles[0] = Tile(66, 2);
    ASSERT_TRUE(bind(next).ok());
    EXPECT_NE(assignment, initial);
    EXPECT_FALSE(pick.Refresh(next, assignment));
    EXPECT_EQ(pick.target, accepted);
  }
}

TEST_F(OverworldGraphicsContextTest, HistoryBindingSurvivesPixelsOnly) {
  MinishTerrain pages;
  MinishTerrain::Page page;
  page.tiles.back() = 1;
  pages.Create(page);
  map_.mutable_current_graphics()->assign(65536, 1);
  std::vector<gfx::Tile16> tiles{Tile(64, 2), Tile(65, 3)};
  std::string binding;
  auto read = [&] {
    return plan_art::BindMinishPage(pages, map_, tiles, &binding);
  };
  // A valid picked tile cannot establish a binding for a broken sibling.
  const auto all = tiles;
  tiles.pop_back();
  EXPECT_FALSE(read().ok());
  EXPECT_TRUE(binding.empty());
  tiles = all;
  const auto initial = read();
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto key = binding;
  ASSERT_EQ(key.size(), 64u);
  (*map_.mutable_current_graphics())[4096] ^= 1;
  const auto changed = read();
  ASSERT_TRUE(changed.ok()) << changed.status();
  EXPECT_NE(initial->target, changed->target);
  EXPECT_EQ(binding, key);
  tiles[0] = Tile(65, 2);
  ASSERT_TRUE(read().ok());
  EXPECT_NE(binding, key);
  tiles[0] = Tile(64, 2);
  *map_.mutable_static_graphics(1) = 0x12;
  ASSERT_TRUE(read().ok());
  EXPECT_NE(binding, key);
}

TEST_F(OverworldGraphicsContextTest, MinishPlanTracksPixelsAndDefinitions) {
  MinishTerrain pages;
  std::vector<gfx::Tile16> tiles{Tile(64, 2), Tile(65, 3), Tile(66, 4)};
  map_.mutable_current_graphics()->assign(65536, 1);
  auto resolve = [&] { return plan_art::BindMinishPage(pages, map_, tiles); };
  EXPECT_FALSE(resolve().ok());
  MinishTerrain::Page first;
  first.tiles[1023] = 1;
  pages.Create(first);
  auto baseline = resolve();
  ASSERT_TRUE(baseline.ok()) << baseline.status();
  EXPECT_TRUE(baseline->Ready());
  EXPECT_EQ(baseline->tiles.back(), 1);
  const auto original = baseline->target;
  tiles[1].tiles_info[2].horizontal_mirror_ = true;
  EXPECT_NE(resolve()->target, original);
  tiles[1].tiles_info[2].horizontal_mirror_ = false;
  EXPECT_EQ(resolve()->target, original);
  const auto pick = plan_art::PickedTileWords(tiles[2]);
  tiles[2] = Tile(68, 4);
  EXPECT_EQ(resolve()->target, original);
  EXPECT_NE(plan_art::PickedTileWords(tiles[2]), pick);
  tiles[2] = Tile(66, 4);
  ASSERT_EQ(plan_art::PickedTileWords(tiles[2]), pick);
  tiles[2].tiles_info[3].horizontal_mirror_ = true;
  EXPECT_NE(plan_art::PickedTileWords(tiles[2]), pick);
  EXPECT_EQ(resolve()->target, original);
  tiles[2].tiles_info[3].horizontal_mirror_ = false;
  tiles[1] = Tile(67, 3);
  EXPECT_NE(resolve()->target, original);
  tiles[1] = Tile(65, 3);
  auto& pixels = *map_.mutable_current_graphics();
  pixels[4096] ^= 1;
  EXPECT_NE(resolve()->target, original);
  pixels[4096] ^= 1;
  EXPECT_EQ(resolve()->target, original);
  (*map_.mutable_current_palette())[33] = gfx::SnesColor(248, 0, 0);
  EXPECT_NE(resolve()->target, original);
  pages.Select(MinishTerrain::kCount - 1);
  EXPECT_FALSE(resolve().ok());
  pages.Create(first);
  EXPECT_NE(resolve()->target.Key(), original.Key());
  tiles.pop_back();
  tiles.pop_back();
  EXPECT_FALSE(resolve().ok());
}

TEST_F(OverworldGraphicsContextTest, DefaultMapHasNoRomIdentity) {
  zelda3::OverworldMap map;
  const auto context = zelda3::DescribeOverworldGraphicsContext(map);
  EXPECT_EQ(context.surface, "overworld_map");
  EXPECT_FALSE(context.graphics_loaded);
  EXPECT_TRUE(context.rom_sha256.empty());
}

TEST_F(OverworldGraphicsContextTest,
       UsesSelectedMapsLoadedSlotsAndPaletteHalves) {
  for (int slot = 0; slot < 8; ++slot) {
    const int tile_index = slot == 7 ? 32 : 5;
    const auto tile = Tile(slot * 64 + tile_index, 3);
    auto result = ResolveOverworldQuadrantTarget(map_, tile, 0x123, 2, &data_);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_FALSE(result->writable_palette);
    EXPECT_FALSE(result->palette_address_limitation.empty());
    EXPECT_EQ(result->sheet_id, 0x10 + slot);
    EXPECT_EQ(result->tile_index, tile_index);
    EXPECT_NE(result->label.find("quadrant 3"), std::string::npos);
    const int half = (slot == 0 || slot == 3 || slot == 4 || slot == 5) ? 8 : 0;
    for (int pixel = 0; pixel < 8; ++pixel) {
      const auto color = map_.current_palette()[3 * 16 + half + pixel];
      EXPECT_EQ(result->palette[pixel].snes(), color.snes());
    }
  }
  auto context =
      MakeOverworldGraphicsEditContext(map_, Tile(64 + 4, 2), 0x234, 0, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(context->owner, &data_);
  EXPECT_EQ(context->targets.size(), 4u);
  EXPECT_NE(context->label.find("area 82"), std::string::npos);

  // An alternate selected-map palette changes display colors without
  // modifying the source sheet or another map's palette.
  (*map_.mutable_current_palette())[2 * 16 + 1] = gfx::SnesColor(248, 0, 0);
  auto alternate =
      ResolveOverworldQuadrantTarget(map_, Tile(64 + 4, 2), 0x234, 0, &data_);
  ASSERT_TRUE(alternate.ok()) << alternate.status();
  EXPECT_EQ(alternate->sheet_id, context->targets.front().sheet_id);
  EXPECT_NE(alternate->palette[1].snes(),
            context->targets.front().palette[1].snes());
}

TEST_F(OverworldGraphicsContextTest,
       RepeatedQuadrantsKeepTheirPhysicalCorners) {
  *map_.mutable_static_graphics(2) = 0x44;
  const gfx::Tile16 tile(
      {0x87, 2, false, false, false}, {0x87, 3, false, true, false},
      {0x87, 4, true, false, false}, {0x87, 5, true, true, false});
  for (int selected = 0; selected < 4; ++selected) {
    auto context =
        MakeOverworldGraphicsEditContext(map_, tile, 0x697, selected, &data_);
    ASSERT_TRUE(context.ok()) << context.status();
    EXPECT_EQ(context->pattern_width, 16);
    EXPECT_EQ(context->pattern_height, 16);
    ASSERT_EQ(context->pattern_cells.size(), 4u);
    EXPECT_EQ(context->pattern_cells.front().target, 0u);
    EXPECT_EQ(context->pattern_cells.front().x, selected % 2);
    EXPECT_EQ(context->pattern_cells.front().y, selected / 2);
    int visited = 0;
    for (const auto& cell : context->pattern_cells) {
      const int q = cell.x + 2 * cell.y;
      ASSERT_GE(q, 0);
      ASSERT_LT(q, 4);
      visited |= 1 << q;
      ASSERT_LT(cell.target, context->targets.size());
      const auto& target = context->targets[cell.target];
      EXPECT_EQ(target.sheet_id, 0x44);
      EXPECT_EQ(target.tile_index, 7);
      EXPECT_EQ(target.palette[6].snes(),
                map_.current_palette()[(q + 2) * 16 + 6].snes());
      EXPECT_EQ(8 * cell.x + (cell.hflip ? 6 : 1), q % 2 ? 14 : 1);
      EXPECT_EQ(8 * cell.y + (cell.vflip ? 5 : 2), q >= 2 ? 13 : 2);
    }
    EXPECT_EQ(visited, 15);
  }
}

TEST_F(OverworldGraphicsContextTest, RefusesAnimatedUnmappedAndMissingSources) {
  EXPECT_EQ(
      ResolveOverworldQuadrantTarget(map_, Tile(7 * 64 + 31, 1), 1, 0, &data_)
          .status()
          .code(),
      absl::StatusCode::kUnimplemented);
  EXPECT_EQ(ResolveOverworldQuadrantTarget(map_, Tile(8 * 64, 1), 1, 0, &data_)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  *map_.mutable_static_graphics(1) = 113;  // Compressed 2bpp.
  EXPECT_EQ(ResolveOverworldQuadrantTarget(map_, Tile(64, 1), 1, 0, &data_)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  *map_.mutable_static_graphics(1) = 0x11;
  data_.sheet_store.Clear();
  EXPECT_EQ(ResolveOverworldQuadrantTarget(map_, Tile(64, 1), 1, 0, &data_)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(ResolveOverworldQuadrantTarget(map_, Tile(64, 1), 1, 4, &data_)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(OverworldGraphicsContextTest,
       WholeTileKeepsEachQuadrantsPaletteAndFlipWithRequestedTileFirst) {
  const gfx::Tile16 tile(gfx::TileInfo(64 + 5, 2, false, false, false),
                         gfx::TileInfo(3 * 64 + 6, 3, false, true, false),
                         gfx::TileInfo(64 + 5, 4, true, false, false),
                         gfx::TileInfo(3 * 64 + 6, 5, true, true, false));
  auto context = MakeOverworldGraphicsEditContext(map_, tile, 0x123, 2, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_EQ(context->targets.size(), 4u);
  const int order[] = {2, 0, 1, 3};
  for (int i = 0; i < 4; ++i) {
    const auto resolved =
        ResolveOverworldQuadrantTarget(map_, tile, 0x123, order[i], &data_);
    ASSERT_TRUE(resolved.ok()) << resolved.status();
    const auto& target = context->targets[i];
    EXPECT_EQ(target.label, resolved->label);
    EXPECT_EQ(target.source_orientation_mask, 1 << order[i]);
    for (int pixel = 0; pixel < 8; ++pixel) {
      EXPECT_EQ(target.palette[pixel].snes(), resolved->palette[pixel].snes());
    }
  }
  // Reused physical tiles remain separate uses because their palettes differ.
  EXPECT_EQ(context->targets[0].sheet_id, context->targets[1].sheet_id);
  EXPECT_EQ(context->targets[0].tile_index, context->targets[1].tile_index);
  EXPECT_NE(context->targets[0].palette[1].snes(),
            context->targets[1].palette[1].snes());
}

TEST_F(OverworldGraphicsContextTest,
       OtherAnimatedQuadrantsAreExplicitlyOmitted) {
  const gfx::TileInfo ordinary(64 + 5, 2, false, false, false);
  const gfx::TileInfo animated(7 * 64 + 1, 2, false, false, false);
  const gfx::Tile16 tile(ordinary, animated, ordinary, ordinary);
  auto context = MakeOverworldGraphicsEditContext(map_, tile, 0x123, 0, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(context->targets.size(), 3u);
  EXPECT_NE(context->limitation.find("Quadrant 2 is omitted"),
            std::string::npos);
  EXPECT_EQ(MakeOverworldGraphicsEditContext(map_, tile, 0x123, 1, &data_)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
}

TEST(OverworldGraphicsContextUiTest, SubscreenStrokeRejectsCameraMovement) {
  surface_canvas::StrokeView view{{10, 20}, 512, 4};
  EXPECT_TRUE(view.Continue({10, 20}, 512, 5));
  EXPECT_FALSE(view.Continue({10, 44}, 512, 6));
  EXPECT_FALSE(view.Continue({11, 20}, 512, 6));
  EXPECT_FALSE(view.Continue({10, 20}, 319, 6));
  EXPECT_FALSE(view.Continue({10, 20}, 512, 7));
}

TEST(OverworldGraphicsContextUiTest, SurfaceControlsKeepHeldCellAt115) {
  auto* previous = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1024, 768);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  for (float width : {320.f, 900.f}) {
    const auto frame = [&](bool dirty, int quadrant) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos({0, 0});
      ImGui::SetNextWindowSize({width, 720});
      ImGui::Begin("Surface controls", nullptr, ImGuiWindowFlags_NoDecoration);
      surface_canvas::DraftStatus(true, dirty);
      const auto minish = ImGui::GetCursorScreenPos().y;
      surface_canvas::DraftStatus(false, dirty);
      std::optional<uint16_t> brush;
      if (dirty)
        brush = 0x134;
      surface_canvas::BrushStatus(brush);
      const auto overlay = ImGui::GetCursorScreenPos().y;
      EXPECT_FALSE(surface_canvas::GraphicsPick(0x134, 0x395, quadrant));
      const auto inspection = ImGui::GetCursorScreenPos().y;
      EXPECT_LE(ImGui::GetItemRectMax().x, width);
      ImGui::End();
      ImGui::Render();
      return std::array<float, 3>{minish, overlay, inspection};
    };
    const auto clean = frame(false, -1);
    for (int quadrant = 0; quadrant < 4; ++quadrant)
      EXPECT_EQ(clean, frame(true, quadrant));
    EXPECT_EQ(clean, frame(false, -1));
  }
  ImGui::DestroyContext(context);
  ImGui::SetCurrentContext(previous);
}

TEST(OverworldGraphicsContextUiTest, InspectorActionUsesActiveQuadrant) {
  gfx::Tilemap blockset;
  Tile16Editor editor(nullptr, &blockset);
  int seen_tile = -1;
  int seen_quadrant = -1;
  editor.set_active_quadrant(3);
  editor.SetOpenGraphicsForQuadrant([&](int tile, int quadrant) {
    seen_tile = tile;
    seen_quadrant = quadrant;
    return absl::OkStatus();
  });
  EXPECT_TRUE(editor.OpenGraphicsForActiveQuadrant().ok());
  EXPECT_EQ(seen_tile, editor.current_tile16());
  EXPECT_EQ(seen_quadrant, 3);
}

TEST(OverworldGraphicsContextRomTest,
     WritablePaletteTracksMainAuxAndInheritedSelectors) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (path == nullptr || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  Rom source;
  zelda3::GameData data;
  ASSERT_TRUE(source.LoadFromFile(path).ok());
  ASSERT_TRUE(zelda3::LoadGameData(source, data).ok());
  const auto version = zelda3::OverworldVersionHelper::GetVersion(source);
  ASSERT_NE(version, zelda3::OverworldVersion::kVanilla);
  const auto group_table =
      zelda3::kVersionConstantsMap.at(data.version).kOverworldMapPaletteGroup;
  const auto area_table =
      zelda3::OverworldVersionHelper::SupportsAreaEnum(version)
          ? zelda3::kOverworldPalettesScreenToSetNew
          : zelda3::kOverworldMapPaletteIds;
  // Read palettes from the project. The selector table is a separate test
  // fixture because native-page projects reject generic writes.
  std::vector<uint8_t> selectors(0x240000, 0);
  selectors[0x7FD9] = source.data()[0x7FD9];
  selectors[zelda3::OverworldCustomASMHasBeenApplied] =
      zelda3::OverworldVersionHelper::GetAsmVersion(source);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(selectors).ok());
  // Controlled selectors in this private in-memory ROM only. The real loader
  // must resolve FF through the previous area's group, not guess from RGB.
  ASSERT_TRUE(rom.WriteByte(area_table + 0x81, 4).ok());
  for (int column = 0; column < 3; ++column) {
    ASSERT_TRUE(rom.WriteByte(group_table + 3 * 4 + column, 0xFF).ok());
    ASSERT_TRUE(rom.WriteByte(group_table + 4 * 4 + column, 7 + column).ok());
  }
  zelda3::OverworldMap parent(0x82, &rom, &data);
  parent.set_main_palette(1);
  zelda3::OverworldMap map(0x83, &rom, &data);
  map.SetParent(0x82);
  map.set_main_palette(0);
  map.InheritAreaProperties(parent);
  map.set_area_palette(3);
  map.LoadAreaGraphics();
  ASSERT_TRUE(map.LoadPalette().ok());
  // Keep each tested quadrant on a known editable sheet; this fixture tests
  // palette routing, independently of the child's graphics assignment.
  for (int slot = 0; slot < 8; ++slot)
    *map.mutable_static_graphics(slot) = 0x11;
  auto resolve = [&](int row, int slot) {
    const gfx::TileInfo tile(slot * 64 + 32, row, false, false, false);
    return ResolveOverworldQuadrantTarget(
        map, gfx::Tile16(tile, tile, tile, tile), 0, 0, &data);
  };
  for (int row = 0; row < 8; ++row) {
    for (int slot = 0; slot < 8; ++slot) {
      auto result = resolve(row, slot);
      ASSERT_TRUE(result.ok()) << result.status();
      const int half =
          (slot == 0 || slot == 3 || slot == 4 || slot == 5) ? 8 : 0;
      if (row < 2 || (row == 7 && half == 0)) {
        EXPECT_FALSE(result->writable_palette);
        EXPECT_FALSE(result->palette_address_limitation.empty());
        continue;
      }
      ASSERT_TRUE(result->writable_palette)
          << result->palette_address_limitation;
      EXPECT_TRUE(ValidateGraphicsPaletteAddressing(*result, &data).ok());
      const auto& binding = *result->writable_palette;
      EXPECT_EQ(binding.row, row);
      EXPECT_EQ(binding.half_offset, half);
      EXPECT_FALSE(binding.colors[0]);
      for (int raw = 1; raw < 8; ++raw) {
        ASSERT_TRUE(binding.colors[raw]);
        const auto& address = *binding.colors[raw];
        EXPECT_EQ(address.group,
                  half == 0 ? zelda3::PaletteAddressGroup::kOverworldMain
                            : zelda3::PaletteAddressGroup::kOverworldAux);
        EXPECT_EQ(address.palette_index, half == 0 ? 1 : (row < 5 ? 7 : 8));
        EXPECT_EQ(address.color_index,
                  (row - (half == 0 || row < 5 ? 2 : 5)) * 7 + raw - 1);
        auto color = zelda3::ReadPaletteColor(data, address);
        ASSERT_TRUE(color.ok());
        EXPECT_EQ(color->snes(), result->palette[raw].snes());
      }
    }
  }
  parent.set_main_palette(0);
  map.InheritAreaProperties(parent);
  ASSERT_TRUE(map.LoadPalette().ok());
  auto alternate = resolve(2, 1);
  ASSERT_TRUE(alternate.ok());
  ASSERT_TRUE(alternate->writable_palette);
  EXPECT_EQ(alternate->writable_palette->colors[1]->palette_index, 0);

  zelda3::GameData foreign;
  const gfx::TileInfo tile(64 + 32, 2, false, false, false);
  EXPECT_EQ(ResolveOverworldQuadrantTarget(
                map, gfx::Tile16(tile, tile, tile, tile), 0, 0, &foreign)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);
  // Even an override with identical RGB does not establish writable provenance.
  auto* display_override = map.mutable_current_palette();
  ASSERT_FALSE(display_override->empty());
  auto unbound = resolve(2, 1);
  ASSERT_TRUE(unbound.ok());
  EXPECT_FALSE(unbound->writable_palette);
  ASSERT_TRUE(map.LoadPalette().ok());
  EXPECT_TRUE(resolve(2, 1)->writable_palette);
}

TEST(OverworldGraphicsContextRomTest, SlotZeroRawZeroUsesAreaBackdrop) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (path == nullptr || !std::filesystem::exists(path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  Rom rom;
  zelda3::GameData data;
  ASSERT_TRUE(rom.LoadFromFile(path).ok());
  ASSERT_TRUE(zelda3::LoadGameData(rom, data).ok());
  zelda3::OverworldMap map(0, &rom, &data);
  map.LoadAreaGraphics();
  ASSERT_TRUE(map.LoadPalette().ok());
  const gfx::TileInfo info(0, 2, false, false, false);
  const gfx::Tile16 tile(info, info, info, info);
  auto result = ResolveOverworldQuadrantTarget(map, tile, 0, 0, &data);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->sheet_id, map.static_graphics(0));
  EXPECT_EQ(result->palette[0].snes(),
            map.current_palette()[2 * 16 + 8].snes());
  EXPECT_EQ(result->palette[0].snes(), map.current_palette()[2 * 16].snes());
  EXPECT_EQ(result->palette[1].snes(),
            map.current_palette()[2 * 16 + 9].snes());
}

TEST(OverworldGraphicsContextRomTest,
     ResolveOverworldPaletteTargetRoutesMainAuxAndFallback) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (path == nullptr || !std::filesystem::exists(path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  Rom rom;
  zelda3::GameData data;
  ASSERT_TRUE(rom.LoadFromFile(path).ok());
  ASSERT_TRUE(zelda3::LoadGameData(rom, data).ok());
  zelda3::OverworldMap map(0, &rom, &data);
  map.LoadAreaGraphics();
  ASSERT_TRUE(map.LoadPalette().ok());

  const gfx::TileInfo main_tile(64, 2, false, false, false);
  auto main_pal = ResolveOverworldPaletteTarget(
      map, gfx::Tile16(main_tile, main_tile, main_tile, main_tile), 0, &data);
  ASSERT_TRUE(main_pal.ok()) << main_pal.status();
  EXPECT_EQ(main_pal->group_name, "ow_main");
  EXPECT_EQ(main_pal->palette_index, map.render_main_palette());
  EXPECT_EQ(main_pal->color_index, 0);
  EXPECT_EQ(main_pal->window_id, "palette.ow_main");

  const gfx::TileInfo aux_tile(0, 2, false, false, false);
  auto aux_pal = ResolveOverworldPaletteTarget(
      map, gfx::Tile16(aux_tile, aux_tile, aux_tile, aux_tile), 0, &data);
  ASSERT_TRUE(aux_pal.ok()) << aux_pal.status();
  EXPECT_EQ(aux_pal->group_name, "ow_aux");
  EXPECT_EQ(aux_pal->color_index, 0);
  EXPECT_EQ(aux_pal->window_id, "palette.ow_aux");
  ASSERT_TRUE(map.palette_addresses()[2 * 16 + 9].has_value());
  EXPECT_EQ(aux_pal->palette_index,
            map.palette_addresses()[2 * 16 + 9]->palette_index);

  auto fallback_pal =
      ResolveOverworldPaletteTarget(map, std::nullopt, 0, &data);
  ASSERT_TRUE(fallback_pal.ok()) << fallback_pal.status();
  EXPECT_EQ(fallback_pal->group_name, "ow_main");
  EXPECT_EQ(fallback_pal->palette_index, map.render_main_palette());
  EXPECT_EQ(fallback_pal->color_index, -1);
  EXPECT_EQ(fallback_pal->window_id, "palette.ow_main");
}

TEST_F(OverworldGraphicsContextTest, ResolvesExpandedBank23SheetsInQuadrants) {
  data_.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  data_.sheet_store.MarkAllSheetsChanged();
  *map_.mutable_static_graphics(2) = 0xF7;
  const auto tile = Tile(2 * 64 + 7, 3);
  auto resolved = ResolveOverworldQuadrantTarget(map_, tile, 0x45, 1, &data_);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  EXPECT_EQ(resolved->sheet_id, 0xF7);
  EXPECT_EQ(resolved->tile_index, 7);

  auto context = MakeOverworldGraphicsEditContext(map_, tile, 0x45, 1, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_FALSE(context->targets.empty());
  EXPECT_EQ(context->targets.front().sheet_id, 0xF7);
}

TEST_F(OverworldGraphicsContextTest,
       Tile8ContextUsesSelectedMapPaletteHalfAndExpandedSheet) {
  data_.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  data_.sheet_store.MarkAllSheetsChanged();
  *map_.mutable_static_graphics(3) = 0xE8;
  auto context =
      MakeOverworldTile8GraphicsEditContext(map_, 3 * 64 + 9, 4, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_EQ(context->targets.size(), 1u);
  const auto& target = context->targets.front();
  EXPECT_EQ(target.sheet_id, 0xE8);
  EXPECT_EQ(target.tile_index, 9);
  // Slot 3 uses the right half (+8) of palette row 4.
  for (int pixel = 0; pixel < 8; ++pixel) {
    EXPECT_EQ(target.palette[pixel].snes(),
              map_.current_palette()[4 * 16 + 8 + pixel].snes());
  }

  // Animated slot 7 tiles (< 32) stay explicitly refused so callers can fall
  // back to direct animated-sheet inspection.
  EXPECT_EQ(MakeOverworldTile8GraphicsEditContext(map_, 7 * 64 + 5, 2, &data_)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
}

TEST(OverworldGraphicsContextUiTest, Tile16EditorHoverAndStampPreviewToggles) {
  gfx::Tilemap blockset;
  Tile16Editor editor(nullptr, &blockset);
  EXPECT_FALSE(editor.show_hover_tooltips());
  EXPECT_TRUE(editor.show_stamp_hover_preview());
  editor.SetShowHoverTooltips(true);
  EXPECT_TRUE(editor.show_hover_tooltips());
  editor.SetShowHoverTooltips(false);
  editor.SetShowStampHoverPreview(false);
  EXPECT_FALSE(editor.show_hover_tooltips());
  EXPECT_FALSE(editor.show_stamp_hover_preview());
}

TEST(OverworldGraphicsContextUiTest,
     AreaGraphicsSelectorAndCanvasDefaultDisableHoverTooltips) {
  EXPECT_FALSE(AreaGraphicsSelectorConfig().show_hover_tooltip);

  OverworldCanvasRenderer renderer(nullptr);
  EXPECT_FALSE(renderer.show_tile_hover_tooltips());
  renderer.SetShowTileHoverTooltips(true);
  EXPECT_TRUE(renderer.show_tile_hover_tooltips());
  renderer.SetShowTileHoverTooltips(false);
  EXPECT_FALSE(renderer.show_tile_hover_tooltips());

  OverworldCollisionOverlay overlay;
  EXPECT_FALSE(overlay.show_hover_tooltip());
  overlay.set_show_hover_tooltip(true);
  EXPECT_TRUE(overlay.show_hover_tooltip());
}

TEST(OverworldGraphicsContextUiTest,
     GraphicsEditorAndPanelsDisableHoverDetailsAndRequestSheetTab) {
  GraphicsEditorState state;
  EXPECT_FALSE(state.show_pixel_info_tooltip);

  // Switching to an already-open sheet must request tab focus so DrawCanvas
  // does not snap back to the prior tab.
  state.open_sheets = {0x00, 0x05};
  state.current_sheet_id = 0x00;
  state.SelectSheet(0x05);
  EXPECT_EQ(state.current_sheet_id, 0x05);
  EXPECT_EQ(state.requested_sheet_tab, std::optional<uint16_t>(0x05));

  GraphicsEditor gfx_editor;
  EXPECT_FALSE(gfx_editor.show_hover_details());
  gfx_editor.SetShowHoverDetails(true);
  EXPECT_TRUE(gfx_editor.show_hover_details());
  EXPECT_TRUE(gfx_editor.state().show_pixel_info_tooltip);

  SheetBrowserPanel browser(&state);
  EXPECT_FALSE(browser.show_hover_details());
  browser.set_show_hover_details(true);
  EXPECT_TRUE(browser.show_hover_details());

  PixelEditorPanel pixel_panel(&state, nullptr, nullptr);
  EXPECT_FALSE(pixel_panel.show_hover_details());
  pixel_panel.set_show_hover_details(true);
  EXPECT_TRUE(pixel_panel.show_hover_details());
  EXPECT_TRUE(state.show_pixel_info_tooltip);

  LinkSpritePanel link_panel(&state, nullptr);
  EXPECT_FALSE(link_panel.show_hover_details());
  link_panel.set_show_hover_details(true);
  EXPECT_TRUE(link_panel.show_hover_details());

  GfxGroupEditor group_panel;
  EXPECT_FALSE(group_panel.show_hover_details());
  group_panel.set_show_hover_details(true);
  EXPECT_TRUE(group_panel.show_hover_details());
}

TEST(OverworldGraphicsContextUiTest,
     GfxGroupEditorClampsOutOfRangePaletteIndex) {
  zelda3::GameData data;
  gfx::SnesPalette p0(std::vector<gfx::SnesColor>{gfx::SnesColor(1, 2, 3)});
  gfx::SnesPalette p1(std::vector<gfx::SnesColor>{gfx::SnesColor(4, 5, 6)});
  data.palette_groups.swords.AddPalette(p0);
  data.palette_groups.swords.AddPalette(p1);

  GfxGroupWorkspaceState ws;
  ws.selected_palette_category = gfx::PaletteCategory::kSword;
  ws.selected_palette_index = 99;

  GfxGroupEditor editor;
  editor.SetWorkspaceState(&ws);
  editor.SetGameData(&data);
  editor.UpdateCurrentPalette();
  EXPECT_EQ(ws.selected_palette_index, 1u);
  ASSERT_NE(editor.current_palette(), nullptr);
  EXPECT_EQ((*editor.current_palette())[0].snes(), p1[0].snes());

  ws.selected_palette_category = gfx::PaletteCategory::kShield;
  ws.selected_palette_index = 5;
  editor.UpdateCurrentPalette();
  EXPECT_EQ(ws.selected_palette_index, 0u);
  EXPECT_EQ(editor.current_palette(), nullptr);
}

TEST(OverworldGraphicsContextUiTest,
     Tile16EditorSelectNextUnusedAndStepFiltered) {
  gfx::Tilemap blockset;
  Tile16Editor editor(nullptr, &blockset);

  Tile16UsageSnapshot snapshot;
  snapshot.tile_count = 8;
  snapshot.map_counts = {3, 0, 2, 1, 0, 4, 0, 5};
  snapshot.asm_hit = {0, 0, 0, 1, 0, 0, 0, 0};
  snapshot.asm_data_available = true;
  snapshot.duplicate_hit = {0, 0, 1, 0, 0, 1, 0, 0};
  snapshot.duplicate_group_sizes = {0, 0, 2, 0, 0, 2, 0, 0};
  FinalizeTile16UsageSnapshot(&snapshot);

  int selected_tile = 0;
  Tile16UsageFilter active_filter = Tile16UsageFilter::kAll;
  Tile16Editor::Services services;
  services.usage_snapshot = [&]() -> const Tile16UsageSnapshot& {
    return snapshot;
  };
  services.usage_filter = [&]() {
    return active_filter;
  };
  services.set_usage_filter = [&](Tile16UsageFilter filter) {
    active_filter = filter;
  };
  services.select_tile = [&](int tile_id) -> absl::Status {
    selected_tile = tile_id;
    return absl::OkStatus();
  };
  editor.SetServices(std::move(services));

  EXPECT_EQ(editor.usage_filter(), Tile16UsageFilter::kAll);
  ASSERT_TRUE(editor.SelectNextUnusedTile16().ok());
  EXPECT_EQ(selected_tile, 1);

  editor.SetUsageFilter(Tile16UsageFilter::kDuplicates);
  EXPECT_EQ(editor.usage_filter(), Tile16UsageFilter::kDuplicates);
  ASSERT_TRUE(editor.StepFilteredTile16(1).ok());
  EXPECT_EQ(selected_tile, 2);

  // Backward wrap across duplicate set (from current_tile16() == 0 -> last dup
  // slot 5).
  ASSERT_TRUE(editor.StepFilteredTile16(-1).ok());
  EXPECT_EQ(selected_tile, 5);

  // The N shortcut must stay inside the Abyss list even when a lower ID
  // has zero map uses. The candidate list alone cannot enable cloning.
  snapshot.allocation_gate.restricted = true;
  snapshot.allocation_gate.MarkInherited(1);
  snapshot.allocation_gate.MarkInherited(4);
  snapshot.allocation_gate.MarkInherited(6);
  snapshot.allocation_gate.Block(Tile16AllocationSource::kFormations, 1);
  editor.SetUsageFilter(Tile16UsageFilter::kAbyssCandidates);
  ASSERT_TRUE(editor.SelectNextUnusedTile16().ok());
  EXPECT_EQ(selected_tile, 4);
  ASSERT_TRUE(editor.StepFilteredTile16(-1).ok());
  EXPECT_EQ(selected_tile, 6);
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, 0).has_value());
}

TEST_F(OverworldGraphicsContextTest,
       ResolveOverworldPaletteTargetFallsBackToMainAreaPalette) {
  map_.set_main_palette(4);
  auto target = ResolveOverworldPaletteTarget(map_, std::nullopt, 0, &data_);
  ASSERT_TRUE(target.ok()) << target.status();
  EXPECT_EQ(target->group_name, "ow_main");
  EXPECT_EQ(target->palette_index, 4);
  EXPECT_EQ(target->color_index, -1);
  EXPECT_EQ(target->window_id, "palette.ow_main");

  // Quadrant targeting a row with empty palette_addresses also falls back
  // cleanly to ow_main / render_main_palette.
  auto quadrant_fallback =
      ResolveOverworldPaletteTarget(map_, Tile(64 + 4, 2), 1, &data_);
  ASSERT_TRUE(quadrant_fallback.ok()) << quadrant_fallback.status();
  EXPECT_EQ(quadrant_fallback->group_name, "ow_main");
  EXPECT_EQ(quadrant_fallback->palette_index, 4);
  EXPECT_EQ(quadrant_fallback->color_index, -1);

  EXPECT_EQ(ResolveOverworldPaletteTarget(map_, std::nullopt, 0, nullptr)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);
  map_.SetGameData(&data_);
  zelda3::GameData foreign;
  EXPECT_EQ(ResolveOverworldPaletteTarget(map_, std::nullopt, 0, &foreign)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);
}

// Sea Zora ($90/$98/$A0) and Lyra catalog maps carry HasGraphicsPreview().
// Live sheet edit must open those overrides as 4bpp preview targets instead of
// refusing with "need an explicit editable source map".
TEST_F(OverworldGraphicsContextTest,
       CatalogGraphicsPreviewMapsOpenLive4bppEditTargets) {
  map_.SetParent(0x90);  // Sea Zora-style special-world parent area.
  zelda3::PreviewTile8 pixels{};
  for (int i = 0; i < 64; ++i) {
    pixels[i] = static_cast<uint8_t>(i % 16);
  }
  constexpr uint16_t kPreviewChar = 0x12;  // tile8 id inside slot 0
  map_.SetGraphicsPreview({{kPreviewChar, pixels}});
  ASSERT_TRUE(map_.HasGraphicsPreview());

  const auto tile = Tile(kPreviewChar, 3);
  auto target = ResolveOverworldQuadrantTarget(map_, tile, /*tile16_id=*/0x2A0,
                                               0, &data_);
  ASSERT_TRUE(target.ok()) << target.status();
  EXPECT_TRUE(target->is_4bpp_preview);
  EXPECT_EQ(target->preview_character_id, kPreviewChar);
  EXPECT_EQ(target->preview_pixels, pixels);
  EXPECT_EQ(target->palette.size(), 16u);
  EXPECT_NE(target->label.find("4bpp preview"), std::string::npos);
  EXPECT_NE(target->palette_address_limitation.find("4bpp"), std::string::npos);

  auto context = MakeOverworldGraphicsEditContext(map_, tile, 0x2A0, 0, &data_);
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_FALSE(context->targets.empty());
  EXPECT_TRUE(context->targets.front().is_4bpp_preview);
  EXPECT_NE(context->limitation.find("4BPP"), std::string::npos);
  EXPECT_EQ(context->limitation.find("explicit editable source map"),
            std::string::npos);

  // Neighbor Tile8s that are not in the preview map still resolve as 3bpp
  // sheet edits on the same catalog map (no hard refuse for HasGraphicsPreview).
  auto sheet_target =
      ResolveOverworldQuadrantTarget(map_, Tile(64 + 5, 2), 0x2A1, 1, &data_);
  ASSERT_TRUE(sheet_target.ok()) << sheet_target.status();
  EXPECT_FALSE(sheet_target->is_4bpp_preview);
  EXPECT_EQ(sheet_target->sheet_id, 0x11);
}

TEST_F(OverworldGraphicsContextTest, LyraStylePreviewCharUsesFull16ColorRow) {
  map_.SetParent(0xA0);  // Lyra / East Kalyxo-style catalog parent.
  zelda3::PreviewTile8 pixels{};
  pixels[0] = 0;
  pixels[1] = 15;
  map_.SetGraphicsPreview({{0x0040, pixels}});  // slot 1, tile index 0
  ASSERT_TRUE(map_.HasGraphicsPreview());

  auto target = ResolveOverworldTile8Target(map_, /*tile8_id=*/0x40,
                                            /*palette_row=*/5, &data_);
  ASSERT_TRUE(target.ok()) << target.status();
  EXPECT_TRUE(target->is_4bpp_preview);
  EXPECT_EQ(target->preview_character_id, 0x40);
  EXPECT_EQ(target->palette.size(), 16u);
  EXPECT_EQ(target->preview_pixels[1], 15);
  EXPECT_TRUE(target->palette[0].is_transparent());
}

// ---- Focused navigation: pure rules ---------------------------------------

zelda3::OverworldBlockset NavWorld() {
  zelda3::OverworldBlockset world(256, std::vector<uint16_t>(256, 0));
  // Map $09 sits at local (1,1): columns 32..63, rows 32..63.
  world[32][32] = 0x20;
  world[33][32] = 0x10;
  world[34][33] = 0x20;
  world[40][50] = 0x30;
  // A tile that belongs to a different map must not be listed for $09.
  world[0][0] = 0x99;
  return world;
}

TEST(FocusedNavigationTest, UsedTile16sAreSortedUniqueAndMapLocal) {
  const auto world = NavWorld();
  const std::vector<int> expected = {0x00, 0x10, 0x20, 0x30};
  EXPECT_EQ(UsedTile16IdsOnMap(world, 0x09), expected);
  const auto other = UsedTile16IdsOnMap(world, 0x00);
  EXPECT_NE(std::find(other.begin(), other.end(), 0x99), other.end());
  EXPECT_EQ(std::find(other.begin(), other.end(), 0x30), other.end());
}

TEST(FocusedNavigationTest, MapStepsWrapInsideTheirOwnWorld) {
  EXPECT_EQ(StepOverworldMapId(0x00, -1, 0xA0), 0x3F);
  EXPECT_EQ(StepOverworldMapId(0x3F, +1, 0xA0), 0x00);
  EXPECT_EQ(StepOverworldMapId(0x40, -1, 0xA0), 0x7F);
  EXPECT_EQ(StepOverworldMapId(0x7F, +1, 0xA0), 0x40);
  EXPECT_EQ(StepOverworldMapId(0x80, -1, 0xA0), 0x9F);
  EXPECT_EQ(StepOverworldMapId(0x9F, +1, 0xA0), 0x80);
  EXPECT_EQ(StepOverworldMapId(0x2A, +1, 0xA0), 0x2B);
  EXPECT_EQ(StepOverworldMapId(0x2A, 0, 0xA0), 0x2A);
}

TEST(FocusedNavigationTest, PickReadsTileAndQuadrantFromDisplayedMap) {
  const auto world = NavWorld();
  // Cell (0,0) of $09 is $20; the four 8x8 corners are the four quadrants.
  const struct {
    int x, y, quadrant;
  } cases[] = {{0, 0, 0},   {15, 0, 1}, {0, 15, 2},
               {15, 15, 3}, {7, 7, 0},  {8, 8, 3}};
  for (const auto& c : cases) {
    const auto picked = PickOverworldPreviewPixel(world, 0x09, c.x, c.y, 0x700);
    ASSERT_TRUE(picked.has_value());
    EXPECT_EQ(picked->map_id, 0x09);
    EXPECT_EQ(picked->tile16_id, 0x20);
    EXPECT_EQ(picked->quadrant, c.quadrant);
  }
  const auto second = PickOverworldPreviewPixel(world, 0x09, 16, 0, 0x700);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->tile16_id, 0x10);
  EXPECT_FALSE(PickOverworldPreviewPixel(world, 0x09, 512, 0, 0x700));
  EXPECT_FALSE(PickOverworldPreviewPixel(world, 0x09, -1, 0, 0x700));
  // A tile beyond the definitions is refused, not clamped.
  EXPECT_FALSE(PickOverworldPreviewPixel(world, 0x09, 0, 0, 0x20));
}

TEST(FocusedNavigationTest, ResolveStepsEachAxisAndKeepsTheOthers) {
  const auto world = NavWorld();
  const OverworldNavState at{0x09, 0x20, 1};
  GraphicsNavRequest request;

  request.kind = GraphicsNavRequest::Kind::kStepMap;
  request.delta = +1;
  auto next = ResolveOverworldNavigation(at, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->map_id, 0x0A);
  EXPECT_EQ(next->tile16_id, 0x20);
  EXPECT_EQ(next->quadrant, 1);

  request.kind = GraphicsNavRequest::Kind::kStepTile16;
  request.delta = +1;
  next = ResolveOverworldNavigation(at, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x30);
  EXPECT_EQ(next->map_id, 0x09);
  request.delta = -1;
  next = ResolveOverworldNavigation(at, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x10);
  // The last used Tile16 wraps to the first.
  next =
      ResolveOverworldNavigation({0x09, 0x30, 0}, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x20);
  request.delta = +1;
  next =
      ResolveOverworldNavigation({0x09, 0x30, 0}, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x00);
  // Tile16s the definitions do not have are never offered.
  next =
      ResolveOverworldNavigation({0x09, 0x20, 0}, request, world, 0xA0, 0x25);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x00);

  request.kind = GraphicsNavRequest::Kind::kStepQuadrant;
  request.delta = +1;
  next =
      ResolveOverworldNavigation({0x09, 0x20, 3}, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->quadrant, 0);
  request.delta = -1;
  next =
      ResolveOverworldNavigation({0x09, 0x20, 0}, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->quadrant, 3);

  request.kind = GraphicsNavRequest::Kind::kPickPreviewPixel;
  request.x = 16;
  request.y = 9;
  next = ResolveOverworldNavigation(at, request, world, 0xA0, 0x700);
  ASSERT_TRUE(next.ok());
  EXPECT_EQ(next->tile16_id, 0x10);
  EXPECT_EQ(next->quadrant, 2);
  request.x = 9999;
  EXPECT_FALSE(
      ResolveOverworldNavigation(at, request, world, 0xA0, 0x700).ok());
  EXPECT_EQ(FormatOverworldNavSummary({0x2A, 0x641, 2}),
            "Map $2A / Tile16 $641 / BL");
}

TEST(FocusedNavigationTest, WheelStepperAccumulatesAndDropsStaleDirection) {
  focused_tile::WheelStepper wheel;
  EXPECT_EQ(wheel.Feed(0.0f), 0);
  EXPECT_EQ(wheel.Feed(0.4f), 0);
  EXPECT_EQ(wheel.Feed(0.4f), 0);
  EXPECT_EQ(wheel.Feed(0.4f), -1);  // wheel up steps backward
  // The stale +0.2 residual is dropped on reversal: -0.9 + -0.2 reaches a full
  // notch only when it is not offset by the old direction.
  EXPECT_EQ(wheel.Feed(-0.9f), 0);
  EXPECT_EQ(wheel.Feed(-0.2f), +1);
  wheel.Reset();
  EXPECT_EQ(wheel.Feed(-1.0f), +1);
  EXPECT_EQ(wheel.Feed(std::nanf("")), 0);
}

TEST(FocusedNavigationTest, StepInSortedIdsHandlesMissingCurrent) {
  const std::vector<int> ids = {10, 20, 30};
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 20, +1), 30);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 30, +1), 10);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 10, -1), 30);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 25, +1), 30);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 25, -1), 20);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 5, -1), 30);
  EXPECT_EQ(focused_tile::StepInSortedIds(ids, 99, +1), 10);
  EXPECT_FALSE(focused_tile::StepInSortedIds({}, 1, +1).has_value());
  EXPECT_FALSE(focused_tile::StepInSortedIds(ids, 10, 0).has_value());
}

TEST(FocusedNavigationTest, ImagePixelMapsScreenToSourceImage) {
  const focused_tile::ImageRect rect{100.0f, 50.0f, 256.0f, 256.0f, 512, 512};
  const auto mid = focused_tile::ImagePixelFromScreen(rect, 100.0f, 50.0f);
  ASSERT_TRUE(mid.has_value());
  EXPECT_EQ(*mid, std::make_pair(0, 0));
  const auto far = focused_tile::ImagePixelFromScreen(rect, 355.9f, 305.9f);
  ASSERT_TRUE(far.has_value());
  EXPECT_EQ(*far, std::make_pair(511, 511));
  EXPECT_FALSE(focused_tile::ImagePixelFromScreen(rect, 99.0f, 60.0f));
  EXPECT_FALSE(focused_tile::ImagePixelFromScreen(rect, 356.0f, 60.0f));
  EXPECT_FALSE(
      focused_tile::ImagePixelFromScreen(focused_tile::ImageRect{}, 1, 1));
  EXPECT_EQ(focused_tile::QuadrantFromTilePixel(16, 32), 0);
  EXPECT_EQ(focused_tile::QuadrantFromTilePixel(24, 40), 3);
  EXPECT_EQ(focused_tile::QuadrantFromTilePixel(31, 32), 1);
  EXPECT_EQ(focused_tile::QuadrantFromTilePixel(16, 47), 2);
}

TEST(FocusedPalettePreviewTest,
     RequestsStepWrapCancelAndNeverPreviewTheSavedRow) {
  using Kind = GraphicsNavRequest::Kind;
  const auto request = [](Kind kind, int delta, int x) {
    GraphicsNavRequest r;
    r.kind = kind;
    r.delta = delta;
    r.x = x;
    return r;
  };
  // Saved row 5. Stepping starts from the shown row and wraps 0..7.
  EXPECT_EQ(ResolveOverworldPalettePreview(5, std::nullopt,
                                           request(Kind::kStepPalette, +1, 0)),
            std::optional<int>(6));
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 6, request(Kind::kStepPalette, +1, 0)),
      std::optional<int>(7));
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 7, request(Kind::kStepPalette, +1, 0)),
      std::optional<int>(0));
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 0, request(Kind::kStepPalette, -1, 0)),
      std::optional<int>(7));
  // Landing on the saved row is "no preview", not a dirty preview.
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 6, request(Kind::kStepPalette, -1, 0)),
      std::nullopt);
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 2, request(Kind::kSetPalette, 0, 5)),
      std::nullopt);
  // A swatch click sets the row; an out-of-range click keeps what was shown.
  EXPECT_EQ(ResolveOverworldPalettePreview(5, std::nullopt,
                                           request(Kind::kSetPalette, 0, 2)),
            std::optional<int>(2));
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 2, request(Kind::kSetPalette, 0, 9)),
      std::optional<int>(2));
  // Cancel and Apply both end with no preview; a zero step changes nothing.
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 2, request(Kind::kCancelPalette, 0, 0)),
      std::nullopt);
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 2, request(Kind::kApplyPalette, 0, 0)),
      std::nullopt);
  EXPECT_EQ(
      ResolveOverworldPalettePreview(5, 2, request(Kind::kStepPalette, 0, 0)),
      std::optional<int>(2));
  // Palette requests never move the focused map, Tile16 or quadrant.
  const OverworldNavState at{0x09, 0x44, 1};
  for (Kind kind : {Kind::kStepPalette, Kind::kSetPalette, Kind::kCancelPalette,
                    Kind::kApplyPalette}) {
    EXPECT_FALSE(ResolveOverworldNavigation(at, request(kind, 1, 3), NavWorld(),
                                            0x140, 0x700)
                     .ok());
  }
}

TEST(FocusedPalettePreviewTest, CountsOnlyThisMapsUses) {
  std::vector<std::vector<uint16_t>> world(256, std::vector<uint16_t>(256, 0));
  world[33][33] = 0x44;  // map $09 spans x 32..63, y 32..63
  world[40][50] = 0x44;
  world[63][63] = 0x44;
  world[0][0] = 0x44;    // another map
  world[64][33] = 0x44;  // map $0A
  EXPECT_EQ(CountTile16UsesOnMap(world, 0x09, 0x44), 3);
  EXPECT_EQ(CountTile16UsesOnMap(world, 0x09, 0x45), 0);
  EXPECT_EQ(CountTile16UsesOnMap(world, 0x00, 0x44), 1);
}

TEST_F(OverworldGraphicsContextTest,
       PaletteViewShowsRealRowsAndPreviewIsDisplayOnly) {
  const auto saved = Tile(5, 3);  // slot 0 uses the right palette half
  const auto view =
      BuildOverworldPaletteView(map_, saved, 0x641, 0, 6, 3, &data_);
  ASSERT_TRUE(view.available) << view.unavailable_reason;
  EXPECT_EQ(view.saved, 3);
  EXPECT_EQ(view.shown, 6);
  EXPECT_TRUE(view.dirty);
  EXPECT_EQ(view.swatch_count, 8);
  EXPECT_NE(view.scope.find("$641"), std::string::npos);
  EXPECT_NE(view.scope.find("3 on this map"), std::string::npos);
  for (int row = 0; row < 8; ++row) {
    for (int i = 0; i < 8; ++i) {
      const auto rgb = map_.current_palette()[row * 16 + 8 + i].rgb();
      const uint32_t expected =
          0xFF000000u | (static_cast<uint32_t>(rgb.z) << 16) |
          (static_cast<uint32_t>(rgb.y) << 8) | static_cast<uint32_t>(rgb.x);
      EXPECT_EQ(view.rows[row][i], expected) << row << "," << i;
    }
  }
  // No preview: clean, and the saved tile is unchanged by building the view.
  const auto clean =
      BuildOverworldPaletteView(map_, saved, 0x641, 0, std::nullopt, 3, &data_);
  EXPECT_FALSE(clean.dirty);
  EXPECT_EQ(clean.shown, clean.saved);
  EXPECT_EQ(saved.tiles_info[0].palette_, 3);
  // The preview tile changes only the focused quadrant.
  const auto previewed = WithOverworldQuadrantPalette(saved, 2, 6);
  EXPECT_EQ(previewed.tiles_info[2].palette_, 6);
  EXPECT_EQ(previewed.tiles_info[0].palette_, 3);
  EXPECT_EQ(previewed.tiles_info[1].palette_, 3);
  EXPECT_EQ(previewed.tiles_info[3].palette_, 3);
  EXPECT_EQ(WithOverworldQuadrantPalette(saved, 4, 6).tiles_info[3].palette_,
            3);
}

namespace {
struct NamedStep final : UndoAction {
  explicit NamedStep(std::string name) : name_(std::move(name)) {}
  absl::Status Undo() override { return absl::OkStatus(); }
  absl::Status Redo() override { return absl::OkStatus(); }
  std::string Description() const override { return name_; }
  std::string name_;
};
}  // namespace

TEST(FocusedPaletteHistoryTest, ClassifiesTopBlockedAndStaleSteps) {
  UndoManager source;
  source.Push(std::make_unique<NamedStep>("map stroke"));
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  const PaletteHistoryRecord record{2, "Tile16 palette"};
  EXPECT_EQ(ClassifyPaletteHistory(source, record, false),
            PaletteHistoryState::kReady);
  // An unrelated step with the same depth never matches by position alone.
  UndoManager other;
  other.Push(std::make_unique<NamedStep>("map stroke"));
  other.Push(std::make_unique<NamedStep>("map stroke"));
  EXPECT_EQ(ClassifyPaletteHistory(other, record, false),
            PaletteHistoryState::kStale);
  // A newer source edit blocks it; the step is not on top.
  source.Push(std::make_unique<NamedStep>("map stroke"));
  EXPECT_EQ(ClassifyPaletteHistory(source, record, false),
            PaletteHistoryState::kBlocked);
  ASSERT_TRUE(source.Undo().ok());
  ASSERT_TRUE(source.Undo().ok());  // the palette step itself
  EXPECT_EQ(ClassifyPaletteHistory(source, record, true),
            PaletteHistoryState::kReady);
  // Any new source edit clears the redo stack, so redo can never match.
  source.Push(std::make_unique<NamedStep>("map stroke"));
  EXPECT_EQ(ClassifyPaletteHistory(source, record, true),
            PaletteHistoryState::kStale);
  source.Clear();
  EXPECT_EQ(ClassifyPaletteHistory(source, record, false),
            PaletteHistoryState::kStale);
}

// Apply A, Undo A in the source, Apply B with the same description and stack
// depth: A's marker must never undo B, with or without a frame in between.
TEST(FocusedPaletteHistoryTest,
     ReplacedStepAtSameDepthIsNeverUndoneByOldMarker) {
  for (const bool observed_between : {true, false}) {
    UndoManager source;
    auto link = std::make_shared<PaletteHistoryLink>();
    link->history = &source;
    source.Push(std::make_unique<NamedStep>("Tile16 palette"));  // A
    const auto record_a = link->RecordApply(1, "Tile16 palette");
    auto marker_a = MakeAppliedPaletteStep(link, record_a, "A");
    ASSERT_TRUE(source.Undo().ok());  // native Undo of A, outside Graphics
    if (observed_between) {
      link->Observe();
      EXPECT_EQ(link->Find(record_a.id), nullptr);
    }
    source.Push(std::make_unique<NamedStep>("Tile16 palette"));  // B
    const auto record_b = link->RecordApply(1, "Tile16 palette");
    auto marker_b = MakeAppliedPaletteStep(link, record_b, "B");
    EXPECT_NE(record_a.id, record_b.id);
    ASSERT_EQ(source.UndoStackSize(), 1u);

    EXPECT_TRUE(marker_a->Undo().ok());  // inert: leaves B alone
    EXPECT_EQ(source.UndoStackSize(), 1u);
    EXPECT_EQ(source.RedoStackSize(), 0u);
    EXPECT_EQ(link->epoch, 0u);
    EXPECT_TRUE(marker_a->Redo().ok());
    EXPECT_EQ(source.UndoStackSize(), 1u);

    ASSERT_TRUE(marker_b->Undo().ok());  // B's own marker still works
    EXPECT_EQ(source.UndoStackSize(), 0u);
    EXPECT_EQ(source.RedoStackSize(), 1u);
    ASSERT_TRUE(marker_b->Redo().ok());
    EXPECT_EQ(source.UndoStackSize(), 1u);
  }
}

// A marker sampled as vacated stays inert even when a later native edit with
// the same description lands at its depth (no Apply recorded it).
TEST(FocusedPaletteHistoryTest, NativeEditAtVacatedDepthIsNotTakenOver) {
  UndoManager source;
  auto link = std::make_shared<PaletteHistoryLink>();
  link->history = &source;
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  auto marker =
      MakeAppliedPaletteStep(link, link->RecordApply(1, "Tile16 palette"), "A");
  ASSERT_TRUE(source.Undo().ok());
  link->Observe();  // the source's per-frame sample
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  EXPECT_TRUE(marker->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 1u);
}

// Two applies stacked: undoing the newer marker first keeps the older valid.
TEST(FocusedPaletteHistoryTest, StackedAppliesStayIndependent) {
  UndoManager source;
  auto link = std::make_shared<PaletteHistoryLink>();
  link->history = &source;
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  auto a =
      MakeAppliedPaletteStep(link, link->RecordApply(1, "Tile16 palette"), "A");
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  auto b =
      MakeAppliedPaletteStep(link, link->RecordApply(2, "Tile16 palette"), "B");
  ASSERT_TRUE(b->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 1u);
  ASSERT_TRUE(a->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 0u);
  ASSERT_TRUE(a->Redo().ok());
  ASSERT_TRUE(b->Redo().ok());
  EXPECT_EQ(source.UndoStackSize(), 2u);
}

TEST(FocusedPaletteHistoryTest, MarkerDelegatesOnlyWhileLinked) {
  UndoManager source;
  source.Push(std::make_unique<NamedStep>("Tile16 palette"));
  auto link = std::make_shared<PaletteHistoryLink>();
  link->history = &source;
  int finished = 0;
  link->finished = [&] {
    ++finished;
  };
  auto marker = MakeAppliedPaletteStep(
      link, link->RecordApply(1, "Tile16 palette"), "label");
  EXPECT_EQ(marker->Description(), "label");
  ASSERT_TRUE(marker->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 0u);
  EXPECT_EQ(link->epoch, 1u);
  EXPECT_EQ(finished, 1);
  ASSERT_TRUE(marker->Redo().ok());
  EXPECT_EQ(source.UndoStackSize(), 1u);
  EXPECT_EQ(link->epoch, 2u);
  // A failing prepare step aborts before anything moves.
  link->prepare = [] {
    return absl::FailedPreconditionError("busy");
  };
  EXPECT_FALSE(marker->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 1u);
  // A destroyed source session is inert.
  link.reset();
  EXPECT_TRUE(marker->Undo().ok());
  EXPECT_EQ(source.UndoStackSize(), 1u);
}

}  // namespace
}  // namespace yaze::editor
