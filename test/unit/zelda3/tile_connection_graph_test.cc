#include "zelda3/overworld/tile_connection_graph.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {
namespace {

using test::native_overworld::NativeDirectoryFixture;

void SeedMapTile16(NativeDirectoryFixture* fixture,
                   const std::vector<gfx::Tile16>& tiles) {
  fixture->SeedNativeSpritePrefix();
  fixture->bytes[overworldItemsAddressBank] = 0x1B;
  fixture->Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture->Word(fixture->Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture->UpgradeToRevision4();
  fixture->AddAuthoringMetadata();
  fixture->AddPageTile16(16);

  const size_t t16_pc = fixture->Entry(400).pc_address;
  for (size_t i = 0; i < tiles.size() && i < 4096; ++i) {
    fixture->Word(t16_pc + i * 8 + 0, gfx::TileInfoToWord(tiles[i].tile0_));
    fixture->Word(t16_pc + i * 8 + 2, gfx::TileInfoToWord(tiles[i].tile1_));
    fixture->Word(t16_pc + i * 8 + 4, gfx::TileInfoToWord(tiles[i].tile2_));
    fixture->Word(t16_pc + i * 8 + 6, gfx::TileInfoToWord(tiles[i].tile3_));
  }
  fixture->Seal();
}

const TileConnectionCandidate* FindCandidate(
    const TileConnectionQueryResult& res, uint16_t tile_id) {
  for (const auto& c : res.candidates) {
    if (c.tile_id == tile_id) {
      return &c;
    }
  }
  return nullptr;
}

TEST(TileConnectionGraphTest,
     RanksContinuedStripAndEmpiricalSeamOverUnrelatedTile) {
  NativeDirectoryFixture fixture;
  std::vector<gfx::Tile16> tiles(16);
  // Tile 1 (anchor): bottom edge uses Tile8s (4, 5) on sheet 0 row 0.
  tiles[1] = gfx::Tile16(gfx::TileInfo(1, 2, false, false, false),
                         gfx::TileInfo(2, 2, false, false, false),
                         gfx::TileInfo(4, 2, false, false, false),
                         gfx::TileInfo(5, 2, false, false, false));
  // Tile 2 (continued strip): top edge uses next sheet row (20=4+16, 21=5+16),
  // bottom uses same strip.
  tiles[2] = gfx::Tile16(gfx::TileInfo(20, 2, false, false, false),
                         gfx::TileInfo(21, 2, false, false, false),
                         gfx::TileInfo(20, 2, false, false, false),
                         gfx::TileInfo(21, 2, false, false, false));
  // Tile 3 (unrelated sky gap): different sheet slot, different palette.
  tiles[3] = gfx::Tile16(gfx::TileInfo(120, 5, false, false, false),
                         gfx::TileInfo(121, 5, false, false, false),
                         gfx::TileInfo(122, 5, false, false, false),
                         gfx::TileInfo(123, 5, false, false, false));
  SeedMapTile16(&fixture, tiles);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.EnableExperimentalPageTile16();

  auto game_data = std::make_unique<GameData>();
  LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  ASSERT_TRUE(LoadGameData(rom, *game_data, gd_opts).ok());
  if (game_data->graphics_buffer.size() < 0x100 * 0x1000) {
    game_data->graphics_buffer.resize(0x100 * 0x1000, 0x00);
  }
  // Give Tile8 4/5 and 20/21 matching seam pixel stripes.
  for (int col = 0; col < 8; ++col) {
    // Sheet 0 in current_gfx (slot 0 -> tile8 0..63). Put matching non-zero
    // color indices on bottom row of 4/5 and top row of 20/21.
    const uint8_t color = static_cast<uint8_t>((col % 6) + 1);
    const size_t p4 = 4 * 0x08 + 7 * 0x80 + col;
    const size_t p5 = 5 * 0x08 + 7 * 0x80 + col;
    const size_t p20 = 0x400 + 4 * 0x08 + col;  // tile 20 = row 1, col 4
    const size_t p21 = 0x400 + 5 * 0x08 + col;  // tile 21 = row 1, col 5
    game_data->graphics_buffer[p4] = color;
    game_data->graphics_buffer[p5] = color;
    game_data->graphics_buffer[p20] = color;
    game_data->graphics_buffer[p21] = color;
  }

  Overworld ow(&rom, game_data.get());
  ASSERT_TRUE(ow.Load(&rom).ok());

  // Set matching tile_type on 4, 5, 20, 21 and mismatched on 120, 121.
  (*ow.mutable_all_tiles_types())[4] = 0x01;
  (*ow.mutable_all_tiles_types())[5] = 0x01;
  (*ow.mutable_all_tiles_types())[20] = 0x01;
  (*ow.mutable_all_tiles_types())[21] = 0x01;
  (*ow.mutable_all_tiles_types())[120] = 0x08;
  (*ow.mutable_all_tiles_types())[121] = 0x08;

  // Record empirical South seams (Tile 1 -> South -> Tile 2) on map 0x8C.
  auto& sw = ow.GetMapTiles(2);
  const int sx = (0x8C % 64 % 8) * 32;
  const int sy = (0x8C % 64 / 8) * 32;
  sw[sx + 2][sy + 2] = 1;
  sw[sx + 2][sy + 3] = 2;
  sw[sx + 3][sy + 2] = 1;
  sw[sx + 3][sy + 3] = 2;

  const auto res_or =
      RankDirectionalConnections(ow, 0x8C, 1, CardinalDir::kSouth, 16);
  ASSERT_TRUE(res_or.ok()) << res_or.status();
  const auto& res = *res_or;
  ASSERT_FALSE(res.candidates.empty());

  const auto* cand2 = FindCandidate(res, 2);
  ASSERT_NE(cand2, nullptr);
  EXPECT_TRUE(cand2->bond_flags & kContinuedStripTile8);
  EXPECT_TRUE(cand2->bond_flags & kEmpiricalMapSeam);
  EXPECT_TRUE(cand2->bond_flags & kTileTypeCompatible);
  EXPECT_EQ(cand2->empirical_seam_count, 2);
  EXPECT_EQ(cand2->same_map_seam_count, 2);

  const auto* cand3 = FindCandidate(res, 3);
  if (cand3 != nullptr) {
    EXPECT_GT(cand2->score, cand3->score);
  }
}

TEST(TileConnectionGraphTest,
     DetectsMirrorClosureExactEdgeAndRejectsBrokenSheetSlots) {
  NativeDirectoryFixture fixture;
  // Map 0x8C loads sheet 0xF9 in slot 2 (which will be out-of-range in
  // graphics_buffer below!).
  fixture.bytes[fixture.Entry(6).pc_address + 0x8C * 8 + 2] = 0xF9;

  std::vector<gfx::Tile16> tiles(16);
  // Tile 1: Left reef corner.
  tiles[1] = gfx::Tile16(gfx::TileInfo(6, 1, false, false, false),
                         gfx::TileInfo(7, 1, false, false, false),
                         gfx::TileInfo(8, 1, false, false, false),
                         gfx::TileInfo(9, 1, false, false, false));
  // Tile 2: Exact HorizontalFlipTile16(tiles[1]) -> Right reef closure!
  tiles[2] = HorizontalFlipTile16(tiles[1]);
  // Tile 3: Flat uniform tile using tile8 10 in every quadrant -> ExactEdge match!
  tiles[3] = gfx::Tile16(gfx::TileInfo(10, 1, false, false, false),
                         gfx::TileInfo(10, 1, false, false, false),
                         gfx::TileInfo(10, 1, false, false, false),
                         gfx::TileInfo(10, 1, false, false, false));
  // Tile 4: Broken slot (uses Tile8 128 in slot 2, which holds out-of-range sheet 0xF9).
  tiles[4] = gfx::Tile16(gfx::TileInfo(128, 1, false, false, false),
                         gfx::TileInfo(128, 1, false, false, false),
                         gfx::TileInfo(128, 1, false, false, false),
                         gfx::TileInfo(128, 1, false, false, false));
  SeedMapTile16(&fixture, tiles);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.EnableExperimentalPageTile16();

  auto game_data = std::make_unique<GameData>();
  LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  ASSERT_TRUE(LoadGameData(rom, *game_data, gd_opts).ok());
  // Truncate graphics_buffer below 0xF9 * 0x1000 so sheet 0xF9 resolves kNone.
  game_data->graphics_buffer.assign(0x80 * 0x1000, 0x22);

  Overworld ow(&rom, game_data.get());
  ASSERT_TRUE(ow.Load(&rom).ok());

  const auto east_res =
      RankDirectionalConnections(ow, 0x8C, 1, CardinalDir::kEast, 16);
  ASSERT_TRUE(east_res.ok()) << east_res.status();
  EXPECT_GE(east_res->rejected_broken_slots, 1);
  EXPECT_EQ(FindCandidate(*east_res, 4), nullptr);

  const auto* mirror_cand = FindCandidate(*east_res, 2);
  ASSERT_NE(mirror_cand, nullptr);
  EXPECT_TRUE(mirror_cand->bond_flags & kMirrorClosureTile8);

  const auto flat_res =
      RankDirectionalConnections(ow, 0x8C, 3, CardinalDir::kEast, 16);
  ASSERT_TRUE(flat_res.ok()) << flat_res.status();
  const auto* exact_cand = FindCandidate(*flat_res, 3);
  ASSERT_NE(exact_cand, nullptr);
  EXPECT_TRUE(exact_cand->bond_flags & kExactEdgeTile8);
}

TEST(TileConnectionGraphTest,
     SolveCellConnectionsHonorsNeighborhoodAndExplicitOverload) {
  NativeDirectoryFixture fixture;
  std::vector<gfx::Tile16> tiles(16);
  tiles[1] = gfx::Tile16(gfx::TileInfo(1, 0, false, false, false),
                         gfx::TileInfo(1, 0, false, false, false),
                         gfx::TileInfo(1, 0, false, false, false),
                         gfx::TileInfo(1, 0, false, false, false));
  tiles[2] = tiles[1];
  tiles[2].tile3_ = gfx::TileInfo(2, 0, false, false, false);
  tiles[3] = gfx::Tile16(gfx::TileInfo(9, 1, false, false, false),
                         gfx::TileInfo(9, 1, false, false, false),
                         gfx::TileInfo(9, 1, false, false, false),
                         gfx::TileInfo(9, 1, false, false, false));
  SeedMapTile16(&fixture, tiles);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.EnableExperimentalPageTile16();

  Overworld ow(&rom, nullptr);
  ASSERT_TRUE(ow.Load(&rom).ok());

  auto& lw = ow.GetMapTiles(0);
  for (int x = 0; x < 32; ++x) {
    for (int y = 0; y < 32; ++y) {
      lw[x][y] = 3;
    }
  }
  for (int x = 4; x <= 6; ++x) {
    for (int y = 4; y <= 6; ++y) {
      lw[x][y] = 1;
    }
  }
  lw[5][5] = 2;  // Current cell surrounded by a 3x3 neighborhood of tile 1.

  const auto cell_res = SolveCellConnections(ow, 0x00, 5, 5, 8);
  ASSERT_TRUE(cell_res.ok()) << cell_res.status();
  EXPECT_EQ(cell_res->current_cell_tile_id, std::optional<uint16_t>(2));
  EXPECT_EQ(cell_res->constraints.north, std::optional<uint16_t>(1));
  EXPECT_EQ(cell_res->constraints.east, std::optional<uint16_t>(1));
  EXPECT_EQ(cell_res->constraints.south, std::optional<uint16_t>(1));
  EXPECT_EQ(cell_res->constraints.west, std::optional<uint16_t>(1));
  ASSERT_FALSE(cell_res->candidates.empty());
  EXPECT_EQ(cell_res->candidates[0].tile_id, 1);

  NeighborTileConstraints explicit_c;
  explicit_c.north = 1;
  const auto explicit_res = SolveCellConnections(ow, 0x00, explicit_c, 8);
  ASSERT_TRUE(explicit_res.ok()) << explicit_res.status();
  ASSERT_FALSE(explicit_res->candidates.empty());

  EXPECT_FALSE(SolveCellConnections(ow, 0x00, -1, 0, 8).ok());
  EXPECT_FALSE(
      SolveCellConnections(ow, 0x00, NeighborTileConstraints{}, 8).ok());
}

}  // namespace
}  // namespace yaze::zelda3
