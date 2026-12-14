#include "cli/handlers/game/overworld_walk_commands.h"

#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "app/gfx/util/compression.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::cli {
namespace {

// Builds a grid from rows of '.', '#', 'b', and 'm' (open, blocked, bush,
// minish-only $65).
WalkGrid Grid(const std::vector<std::string>& rows) {
  WalkGrid grid;
  grid.height = static_cast<int>(rows.size());
  grid.width = static_cast<int>(rows.front().size());
  for (const auto& row : rows) {
    for (char c : row) {
      grid.cells.push_back(c == '.'   ? kWalkOpen
                           : c == 'b' ? kWalkBush
                           : c == 'm' ? kWalkMinish
                                      : kWalkBlocked);
    }
  }
  return grid;
}

TEST(OverworldWalkFloodTest, LabelsComponentsInRowMajorOrder) {
  const auto grid = Grid({
      "..#..",
      "..#..",
      "#####",
      "....#",
  });
  const auto flood = FloodWalkComponents(grid, /*allow_bush=*/false);
  ASSERT_EQ(flood.components.size(), 3u);
  EXPECT_EQ(flood.components[0].cells, 4);  // top-left block
  EXPECT_EQ(flood.components[1].cells, 4);  // top-right block
  EXPECT_EQ(flood.components[2].cells, 4);  // bottom row
  EXPECT_EQ(flood.labels[0], 0);
  EXPECT_EQ(flood.labels[3], 1);
  EXPECT_EQ(flood.labels[15], 2);
  EXPECT_EQ(flood.labels[2], -1);
}

TEST(OverworldWalkFloodTest, BushesJoinComponentsOnlyWhenAllowed) {
  const auto grid = Grid({
      "..b..",
      "..b..",
  });
  EXPECT_EQ(FloodWalkComponents(grid, false).components.size(), 2u);
  const auto with_bush = FloodWalkComponents(grid, true);
  ASSERT_EQ(with_bush.components.size(), 1u);
  EXPECT_EQ(with_bush.components[0].cells, 10);
}

TEST(OverworldWalkFloodTest, DiagonalCellsDoNotConnect) {
  const auto grid = Grid({
      ".#",
      "#.",
  });
  EXPECT_EQ(FloodWalkComponents(grid, true).components.size(), 2u);
}

TEST(OverworldWalkFloodTest, EdgeRangesAreTile16Units) {
  // 8x4 cells = 4x2 tile16. Component touches north at cells 2..5 and the
  // east edge at cell rows 0..1.
  const auto grid = Grid({
      "##......",
      "##......",
      "########",
      "........",
  });
  const auto flood = FloodWalkComponents(grid, false);
  ASSERT_EQ(flood.components.size(), 2u);
  const auto& top = flood.components[0];
  EXPECT_EQ(top.edge_tile16[0], (std::array<int, 2>{1, 3}));    // N
  EXPECT_EQ(top.edge_tile16[1], (std::array<int, 2>{-1, -1}));  // S
  EXPECT_EQ(top.edge_tile16[2], (std::array<int, 2>{-1, -1}));  // W
  EXPECT_EQ(top.edge_tile16[3], (std::array<int, 2>{0, 0}));    // E
  const auto& bottom = flood.components[1];
  EXPECT_EQ(bottom.edge_tile16[1], (std::array<int, 2>{0, 3}));
  EXPECT_EQ(bottom.edge_tile16[2], (std::array<int, 2>{1, 1}));
  EXPECT_EQ(bottom.edge_tile16[3], (std::array<int, 2>{1, 1}));
  EXPECT_EQ(bottom.min_y, 3);
  EXPECT_EQ(bottom.max_x, 7);
}

TEST(OverworldWalkFloodTest, Tile16LookupUsesOwnCellsThenRing) {
  // Tile16 (1,1) covers cells (2..3, 2..3), all blocked. Open ground lies
  // directly below it, so the ring lookup finds that component.
  const auto grid = Grid({
      "........",
      "........",
      "##..##..",
      "##..##..",
      "######..",
      "##..####",
  });
  const auto flood = FloodWalkComponents(grid, false);
  // Tile16 (0,0) sits on open cells.
  EXPECT_EQ(WalkComponentsAtTile16(flood, grid, 0, 0),
            std::vector<int>{flood.labels[0]});
  // Tile16 (0,1) is fully blocked; its ring touches the top component above
  // and the open cells to its right.
  EXPECT_EQ(WalkComponentsAtTile16(flood, grid, 0, 1),
            std::vector<int>{flood.labels[0]});
  // Tile16 (0,2): own cells (0..1, 4..5) blocked; ring has open (2,5),
  // which is its own component.
  const int lone = flood.labels[5 * 8 + 2];
  ASSERT_GE(lone, 0);
  EXPECT_NE(lone, flood.labels[0]);
  EXPECT_EQ(WalkComponentsAtTile16(flood, grid, 0, 2), std::vector<int>{lone});
  // Out-of-area tiles return nothing.
  EXPECT_TRUE(WalkComponentsAtTile16(flood, grid, 9, 9).empty());
}

TEST(OverworldWalkFloodTest,
     EdgeRunsPreserveDisjointIntervalsSingleCellContactsAndCorners) {
  // 8x6 grid (4x3 tile16s):
  // - Component 0 reaches all 4 edges with disconnected runs, single-cell
  //   contacts (including gaps inside tile16 (3,1): row 2 blocked, row 3 open,
  //   and inside tile16 (3,2): row 4 blocked, row 5 open), and corners (0,0),
  //   (7,0), (0,5), (7,5) counted on both intersecting sides.
  const auto grid = Grid({
      "..#.#...",
      "........",
      ".###.###",
      "#.......",
      "....#..#",
      "..###...",
  });
  const auto flood = FloodWalkComponents(grid, /*allow_bush=*/false);
  ASSERT_EQ(flood.components.size(), 1u);
  const auto& c = flood.components[0];

  // Existing tile16 min/max ranges remain unchanged.
  EXPECT_EQ(c.edge_tile16[0], (std::array<int, 2>{0, 3}));  // N
  EXPECT_EQ(c.edge_tile16[1], (std::array<int, 2>{0, 3}));  // S
  EXPECT_EQ(c.edge_tile16[2], (std::array<int, 2>{0, 2}));  // W
  EXPECT_EQ(c.edge_tile16[3], (std::array<int, 2>{0, 2}));  // E

  // Exact tile8 edge runs preserve all gaps and count corners on both sides.
  EXPECT_EQ(c.edge_runs_tile8[0],
            (std::vector<std::array<int, 2>>{{0, 1}, {3, 3}, {5, 7}}));
  EXPECT_EQ(c.edge_runs_tile8[1],
            (std::vector<std::array<int, 2>>{{0, 1}, {5, 7}}));
  EXPECT_EQ(c.edge_runs_tile8[2],
            (std::vector<std::array<int, 2>>{{0, 2}, {4, 5}}));
  EXPECT_EQ(c.edge_runs_tile8[3],
            (std::vector<std::array<int, 2>>{{0, 1}, {3, 3}, {5, 5}}));

  // Isolated interior component has empty edge_runs_tile8 on every side.
  const auto island = Grid({
      "####",
      "#..#",
      "#..#",
      "####",
  });
  const auto island_flood = FloodWalkComponents(island, false);
  ASSERT_EQ(island_flood.components.size(), 1u);
  for (size_t e = 0; e < 4; ++e) {
    EXPECT_EQ(island_flood.components[0].edge_tile16[e],
              (std::array<int, 2>{-1, -1}));
    EXPECT_TRUE(island_flood.components[0].edge_runs_tile8[e].empty());
  }
}

TEST(OverworldWalkCliTest, EdgeRunsJsonReportsOrderedTile8IntervalsViaCli) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.bytes[zelda3::overworldTilesType + 0x001] = 0x00;  // walkable
  fixture.bytes[zelda3::overworldTilesType + 0x002] = 0x01;  // solid

  auto set_tile16 = [&](int id, uint16_t tl, uint16_t tr, uint16_t bl,
                        uint16_t br) {
    const size_t pc = fixture.Entry(400).pc_address + id * 8;
    fixture.Word(pc + 0, tl);
    fixture.Word(pc + 2, tr);
    fixture.Word(pc + 4, bl);
    fixture.Word(pc + 6, br);
  };
  set_tile16(0, 0x002, 0x002, 0x002, 0x002);  // all solid
  set_tile16(1, 0x001, 0x001, 0x001, 0x001);  // all walkable
  set_tile16(2, 0x001, 0x002, 0x001, 0x001);  // TR solid, BR walkable

  auto set_tile32 = [&](int id, uint8_t tl, uint8_t tr, uint8_t bl,
                        uint8_t br) {
    const int group = id / 4;
    const int sub = id % 4;
    fixture.bytes[fixture.Entry(401).pc_address + group * 6 + sub] = tl;
    fixture.bytes[fixture.Entry(402).pc_address + group * 6 + sub] = tr;
    fixture.bytes[fixture.Entry(403).pc_address + group * 6 + sub] = bl;
    fixture.bytes[fixture.Entry(404).pc_address + group * 6 + sub] = br;
  };
  set_tile32(0, 0, 0, 0, 0);  // solid 4x4 tile8
  set_tile32(1, 1, 1, 1, 1);  // open 4x4 tile8
  set_tile32(2, 1, 0, 1,
             1);  // east edge: top solid (20-21), bottom open (22-23)
  set_tile32(3, 1, 0, 1, 2);  // east edge: 28-30 solid, 31 open
  set_tile32(4, 1, 0, 1, 0);  // east edge: 24-27 solid
  set_tile32(5, 1, 2, 1, 0);  // east edge: 32 solid, 33 open, 34-35 solid

  // Empty stream (all Tile32 #0) for maps other than 0x02, high stream = all 0.
  const size_t empty_stream_pc = 0x240100;
  fixture.bytes[empty_stream_pc + 0] = 0xE4;
  fixture.bytes[empty_stream_pc + 1] = 0xFF;
  fixture.bytes[empty_stream_pc + 2] = 0x00;
  fixture.bytes[empty_stream_pc + 3] = 0xFF;

  std::vector<uint8_t> map02_low(256, 0);
  for (int ty32 = 5; ty32 <= 8; ++ty32) {
    map02_low[ty32 * 16 + 14] = 1;
  }
  map02_low[5 * 16 + 15] = 2;
  map02_low[6 * 16 + 15] = 4;
  map02_low[7 * 16 + 15] = 3;
  map02_low[8 * 16 + 15] = 5;
  int compressed_sz = 0;
  auto packed = gfx::HyruleMagicCompress(
      map02_low.data(), static_cast<int>(map02_low.size()), &compressed_sz, 1);
  ASSERT_GT(compressed_sz, 0);
  const size_t map02_low_pc = 0x240200;
  std::copy(packed.begin(), packed.begin() + compressed_sz,
            fixture.bytes.begin() + map02_low_pc);

  for (int m = 0; m < 192; ++m) {
    fixture.Long(
        fixture.Entry(20).pc_address + m * 3,
        test::native_overworld::NativeDirectoryFixture::Snes(empty_stream_pc));
    fixture.Long(fixture.Entry(21).pc_address + m * 3,
                 test::native_overworld::NativeDirectoryFixture::Snes(
                     m == 0x02 ? map02_low_pc : empty_stream_pc));
  }
  fixture.Seal();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  handlers::OverworldWalkCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--map=0x02", "--walkable=00", "--min-cells=1", "--format=json"}, &rom,
      &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;

  const auto doc = nlohmann::json::parse(output, nullptr, false);
  ASSERT_TRUE(doc.is_object()) << output;
  const auto& walk =
      doc.contains("Overworld Walk") ? doc["Overworld Walk"] : doc;
  ASSERT_EQ(walk["components"].size(), 1u);
  const auto& comp = walk["components"][0];
  EXPECT_EQ(comp["edges"], nlohmann::json::array({"E:11-16"}));
  ASSERT_TRUE(comp.contains("edge_runs_tile8"));
  const auto& runs = comp["edge_runs_tile8"];
  EXPECT_EQ(runs["N"], nlohmann::json::array());
  EXPECT_EQ(runs["S"], nlohmann::json::array());
  EXPECT_EQ(runs["W"], nlohmann::json::array());
  EXPECT_EQ(runs["E"], nlohmann::json::parse("[[22,23],[31,31],[33,33]]"));
}

// Builds the OW 0x18 F1 strip (tile16 cols 32..36, rows 9..20; area Y0 = 1536)
// matching the Oracle ROM layout audited in ow_passage_f1_f2_1214.md.
WalkGrid BuildOw18StripGrid() {
  WalkGrid grid;
  grid.width = 128;   // 64 tile16 (large area 0x18)
  grid.height = 128;  // 64 tile16
  grid.cells.assign(static_cast<size_t>(grid.width) * grid.height,
                    kWalkBlocked);
  auto set_t16 = [&](int tx, int ty, uint8_t tl, uint8_t tr, uint8_t bl,
                     uint8_t br) {
    const int cx = tx * 2;
    const int cy = ty * 2;
    grid.cells[static_cast<size_t>(cy) * grid.width + cx] = tl;
    grid.cells[static_cast<size_t>(cy) * grid.width + cx + 1] = tr;
    grid.cells[static_cast<size_t>(cy + 1) * grid.width + cx] = bl;
    grid.cells[static_cast<size_t>(cy + 1) * grid.width + cx + 1] = br;
  };
  constexpr uint8_t O = kWalkOpen;
  constexpr uint8_t B = kWalkBlocked;
  constexpr uint8_t M = kWalkMinish;

  for (int ty = 9; ty <= 11; ++ty) {
    for (int tx = 32; tx <= 36; ++tx) {
      set_t16(tx, ty, O, O, O, O);  // 0x034: [48, 48; 48, 48]
    }
  }
  set_t16(32, 11, O, O, B, O);  // 0x041: [00, 48; 02, 00]
  for (int tx = 33; tx <= 36; ++tx) {
    set_t16(tx, 12, O, O, O, O);  // 0x034
  }
  set_t16(32, 12, B, M, B, M);  // 0x033: [02, 65; 02, 65]

  // Row 13 (local y = 208..223): 0x033 | 0x31F | 0x339 | 0x274.
  set_t16(32, 13, B, M, B, M);  // 0x033
  set_t16(33, 13, O, O, O, O);  // 0x31F: [48, 00; 48, 00]
  set_t16(34, 13, B, B, O, B);  // 0x339: [01, 01; 00, 02]
  set_t16(35, 13, B, B, B, B);  // 0x274: [01, 01; 02, 02]
  set_t16(36, 13, B, B, B, B);  // 0x274

  // Rows 14..17 (local y = 224..287): 0x033 | 0x15B | solid cliff.
  for (int ty = 14; ty <= 17; ++ty) {
    set_t16(32, ty, B, M, B, M);  // 0x033: [02, 65; 02, 65]
    set_t16(33, ty, O, M, O, M);  // 0x15B: [48, 65; 48, 65]
  }
  // Row 18 (local y = 288..303): 0x033 | 0x10A ([48, 01; 48, 01]).
  set_t16(32, 18, B, M, B, M);
  set_t16(33, 18, O, B, O, B);

  // South clearing below the strip (tile16 cols 32..36, rows 19..20).
  for (int ty = 19; ty <= 20; ++ty) {
    for (int tx = 32; tx <= 36; ++tx) {
      set_t16(tx, ty, O, O, O, O);
    }
  }
  return grid;
}

// Builds the OW 0x23 -> 0x1C F2 strip: a single tile8 row (local y = 56..63)
// of $00 between solid canopy (row 6) and solid moat wall (rows 8..9).
WalkGrid BuildOw23StripGrid() {
  WalkGrid grid;
  grid.width = 128;   // 64 tile16 (large area 0x23)
  grid.height = 128;  // 64 tile16
  grid.cells.assign(static_cast<size_t>(grid.width) * grid.height,
                    kWalkBlocked);
  auto set_t16 = [&](int tx, int ty, uint8_t tl, uint8_t tr, uint8_t bl,
                     uint8_t br) {
    const int cx = tx * 2;
    const int cy = ty * 2;
    grid.cells[static_cast<size_t>(cy) * grid.width + cx] = tl;
    grid.cells[static_cast<size_t>(cy) * grid.width + cx + 1] = tr;
    grid.cells[static_cast<size_t>(cy + 1) * grid.width + cx] = bl;
    grid.cells[static_cast<size_t>(cy + 1) * grid.width + cx + 1] = br;
  };
  constexpr uint8_t O = kWalkOpen;
  constexpr uint8_t B = kWalkBlocked;

  for (int ty = 2; ty <= 5; ++ty) {
    for (int tx = 30; tx <= 33; ++tx) {
      set_t16(tx, ty, O, O, O, O);
    }
  }
  for (int tx = 34; tx <= 41; ++tx) {
    set_t16(tx, 3, B, B, O, O);  // 0x09B/0x09C/0x09D: [01, 01; 00, 00]
    set_t16(tx, 4, B, B, B, B);  // 0x274: [01, 01; 02, 02]
  }
  for (int ty = 2; ty <= 5; ++ty) {
    for (int tx = 42; tx <= 44; ++tx) {
      set_t16(tx, ty, O, O, O, O);
    }
  }
  return grid;
}

TEST(OverworldWalkBodyTest, Ow18StripReproducesAllFiveI30TesterStops) {
  const WalkGrid grid = BuildOw18StripGrid();
  constexpr int kArea18Y0 = 1536;
  constexpr int kStartLocalY = 1680 - kArea18Y0;  // 144

  // Stop 1: down at x = 528 stops at y = 1736 (local 200) on 0x15B ($65).
  EXPECT_EQ(kArea18Y0 + WalkLinkUntilBlocked(grid, 528, kStartLocalY,
                                             WalkDirection::kDown, false,
                                             WalkBodyMode::kLink),
            1736);
  // Stop 2: down at x = 520 stops at y = 1704 (local 168) on 0x033 ($65).
  EXPECT_EQ(kArea18Y0 + WalkLinkUntilBlocked(grid, 520, kStartLocalY,
                                             WalkDirection::kDown, false,
                                             WalkBodyMode::kLink),
            1704);
  // Stop 3: down at x = 541, 544, 553 stops at y = 1720 (local 184) on cliff.
  for (int x : {541, 544, 553}) {
    EXPECT_EQ(kArea18Y0 + WalkLinkUntilBlocked(grid, x, kStartLocalY,
                                               WalkDirection::kDown, false,
                                               WalkBodyMode::kLink),
              1720)
        << "x=" << x;
  }
  // Stop 4: left from (528, 1720) stops immediately at x = 528 on 0x033 ($65).
  EXPECT_EQ(
      WalkLinkUntilBlocked(grid, 528, 1720 - kArea18Y0, WalkDirection::kLeft,
                           false, WalkBodyMode::kLink),
      528);
  // Stop 5: left from (528, 1736) stops immediately at x = 528 on 0x033 ($65).
  EXPECT_EQ(
      WalkLinkUntilBlocked(grid, 528, 1736 - kArea18Y0, WalkDirection::kLeft,
                           false, WalkBodyMode::kLink),
      528);

  // Minish mode clears the $65 blocks at x = 520 (down into south clearing)
  // and steps left across 0x033's $65 half to x = 520 (solid $02 at x = 519).
  EXPECT_GE(kArea18Y0 + WalkLinkUntilBlocked(grid, 520, kStartLocalY,
                                             WalkDirection::kDown, false,
                                             WalkBodyMode::kMinish),
            1840);
  EXPECT_EQ(
      WalkLinkUntilBlocked(grid, 528, 1736 - kArea18Y0, WalkDirection::kLeft,
                           false, WalkBodyMode::kMinish),
      520);
}

TEST(OverworldWalkBodyTest, Ow18StripNotConnectedForLinkAndConnectedForMinish) {
  const WalkGrid grid = BuildOw18StripGrid();

  const auto tile8 = FloodWalkComponents(grid, false, WalkBodyMode::kTile8);
  const auto link = FloodWalkComponents(grid, false, WalkBodyMode::kLink);
  const auto minish = FloodWalkComponents(grid, false, WalkBodyMode::kMinish);

  const auto north_t8 = WalkComponentsAtTile16(tile8, grid, 33, 10);
  const auto south_t8 = WalkComponentsAtTile16(tile8, grid, 33, 19);
  ASSERT_EQ(north_t8.size(), 1u);
  EXPECT_EQ(north_t8, south_t8);  // Legacy 8px mode reports connected.

  const auto north_link = WalkComponentsAtTile16(link, grid, 33, 10);
  const auto south_link = WalkComponentsAtTile16(link, grid, 33, 19);
  ASSERT_EQ(north_link.size(), 1u);
  ASSERT_EQ(south_link.size(), 1u);
  EXPECT_NE(north_link[0], south_link[0]);  // Human Link cannot pass $65 strip.

  const auto north_minish = WalkComponentsAtTile16(minish, grid, 33, 10);
  const auto south_minish = WalkComponentsAtTile16(minish, grid, 33, 19);
  ASSERT_EQ(north_minish.size(), 1u);
  EXPECT_EQ(north_minish, south_minish);  // Minish walks through $65 strip.
}

TEST(OverworldWalkBodyTest, Ow23StripSingleTile8RowNotConnectedForLink) {
  const WalkGrid grid = BuildOw23StripGrid();

  const auto tile8 = FloodWalkComponents(grid, false, WalkBodyMode::kTile8);
  const auto link = FloodWalkComponents(grid, false, WalkBodyMode::kLink);
  const auto minish = FloodWalkComponents(grid, false, WalkBodyMode::kMinish);

  const auto west_t8 = WalkComponentsAtTile16(tile8, grid, 31, 3);
  const auto east_t8 = WalkComponentsAtTile16(tile8, grid, 43, 3);
  ASSERT_EQ(west_t8.size(), 1u);
  EXPECT_EQ(west_t8, east_t8);  // Legacy 8px mode squeezes through 8px row.

  const auto west_link = WalkComponentsAtTile16(link, grid, 31, 3);
  const auto east_link = WalkComponentsAtTile16(link, grid, 43, 3);
  ASSERT_EQ(west_link.size(), 1u);
  ASSERT_EQ(east_link.size(), 1u);
  EXPECT_NE(west_link[0], east_link[0]);

  const auto west_minish = WalkComponentsAtTile16(minish, grid, 31, 3);
  const auto east_minish = WalkComponentsAtTile16(minish, grid, 43, 3);
  ASSERT_EQ(west_minish.size(), 1u);
  ASSERT_EQ(east_minish.size(), 1u);
  EXPECT_NE(west_minish[0], east_minish[0]);

  // Horizontal right probes from the west edge (x = 528) block at both rows.
  EXPECT_FALSE(CanLinkStep(grid, 528, 40, WalkDirection::kRight, false,
                           WalkBodyMode::kLink));
  EXPECT_FALSE(CanLinkStep(grid, 528, 48, WalkDirection::kRight, false,
                           WalkBodyMode::kLink));
}

TEST(OverworldWalkBodyTest, OrdinaryOpenFieldAndMinishTileRulesControls) {
  // Ordinary 16px-wide corridor connects two clearings in every body mode.
  const auto open_field = Grid({
      "....##....",
      "..........",
      "..........",
      "....##....",
  });
  for (WalkBodyMode mode :
       {WalkBodyMode::kTile8, WalkBodyMode::kLink, WalkBodyMode::kMinish}) {
    const auto flood = FloodWalkComponents(open_field, false, mode);
    ASSERT_EQ(flood.components.size(), 1u);
    EXPECT_EQ(WalkComponentsAtTile16(flood, open_field, 0, 0),
              WalkComponentsAtTile16(flood, open_field, 4, 0));
  }

  // Diagonal pinch does not connect 16x16 bodies, and shared corner cell
  // preserves both component ids in WalkComponentsAtTile16.
  const auto pinch = Grid({
      "..#.",
      "....",
      "#...",
      "##..",
  });
  const auto pinch_link =
      FloodWalkComponents(pinch, false, WalkBodyMode::kLink);
  ASSERT_EQ(pinch_link.components.size(), 2u);
  EXPECT_EQ(WalkComponentsAtTile16(pinch_link, pinch, 0, 0),
            (std::vector<int>{0, 1}));

  // MinishTile_AllQuadrants parity (Masks/mask_routines.asm:2219-2263).
  EXPECT_TRUE(IsMinishTile16Passable({0x02, 0x65, 0x02, 0x65}));   // 0x033
  EXPECT_TRUE(IsMinishTile16Passable({0x48, 0x65, 0x48, 0x65}));   // 0x15B
  EXPECT_FALSE(IsMinishTile16Passable({0x02, 0x02, 0x02, 0x65}));  // 0x330
  EXPECT_FALSE(IsMinishTile16Passable({0x08, 0x65, 0x65, 0x65}));  // water
}

TEST(OverworldWalkCliTest, BodyModesAndDefaultByteIdenticalOutputViaCli) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.bytes[zelda3::overworldTilesType + 0x001] = 0x00;  // open
  fixture.bytes[zelda3::overworldTilesType + 0x002] = 0x01;  // solid
  fixture.bytes[zelda3::overworldTilesType + 0x003] = 0x48;  // grass
  fixture.bytes[zelda3::overworldTilesType + 0x004] = 0x65;  // minish-only
  fixture.bytes[zelda3::overworldTilesType + 0x005] = 0x64;  // minish portal
  fixture.bytes[zelda3::overworldTilesType + 0x006] = 0x02;  // tree solid

  auto set_tile16 = [&](int id, uint16_t tl, uint16_t tr, uint16_t bl,
                        uint16_t br) {
    const size_t pc = fixture.Entry(400).pc_address + id * 8;
    fixture.Word(pc + 0, tl);
    fixture.Word(pc + 2, tr);
    fixture.Word(pc + 4, bl);
    fixture.Word(pc + 6, br);
  };
  set_tile16(0, 0x002, 0x002, 0x002, 0x002);  // solid $01
  set_tile16(1, 0x001, 0x001, 0x001, 0x001);  // open $00
  set_tile16(2, 0x006, 0x004, 0x006, 0x004);  // 0x033: [02, 65; 02, 65]
  set_tile16(3, 0x003, 0x004, 0x003, 0x004);  // 0x15B: [48, 65; 48, 65]
  set_tile16(4, 0x002, 0x002, 0x001, 0x001);  // 0x09B: [01, 01; 00, 00]
  set_tile16(5, 0x005, 0x005, 0x005, 0x005);  // $64 portal/stump

  auto set_tile32 = [&](int id, uint8_t tl, uint8_t tr, uint8_t bl,
                        uint8_t br) {
    const int group = id / 4;
    const int sub = id % 4;
    fixture.bytes[fixture.Entry(401).pc_address + group * 6 + sub] = tl;
    fixture.bytes[fixture.Entry(402).pc_address + group * 6 + sub] = tr;
    fixture.bytes[fixture.Entry(403).pc_address + group * 6 + sub] = bl;
    fixture.bytes[fixture.Entry(404).pc_address + group * 6 + sub] = br;
  };
  set_tile32(0, 0, 0, 0, 0);  // solid
  set_tile32(1, 1, 1, 1, 1);  // open
  set_tile32(2, 2, 3, 2, 3);  // vertical $18-like Minish strip
  set_tile32(3, 4, 4, 0, 0);  // horizontal $23-like 8px strip
  set_tile32(4, 5, 1, 1, 1);  // open with $64 portal at TL

  const size_t empty_stream_pc = 0x240100;
  fixture.bytes[empty_stream_pc + 0] = 0xE4;
  fixture.bytes[empty_stream_pc + 1] = 0xFF;
  fixture.bytes[empty_stream_pc + 2] = 0x00;
  fixture.bytes[empty_stream_pc + 3] = 0xFF;

  std::vector<uint8_t> map02_low(256, 0);
  // Region A ($18 strip): north (4,2) -> strip -> south (4,6).
  map02_low[1 * 16 + 2] = 4;
  map02_low[2 * 16 + 2] = 2;
  map02_low[3 * 16 + 2] = 1;
  // Region B ($23 8px strip): west (4,12) -> strip -> east (8,12).
  map02_low[6 * 16 + 2] = 1;
  map02_low[6 * 16 + 3] = 3;
  map02_low[6 * 16 + 4] = 1;
  // Region C (open field control): field_a (4,20) -> open -> field_b (8,20).
  map02_low[10 * 16 + 2] = 1;
  map02_low[10 * 16 + 3] = 1;
  map02_low[10 * 16 + 4] = 1;

  int compressed_sz = 0;
  auto packed = gfx::HyruleMagicCompress(
      map02_low.data(), static_cast<int>(map02_low.size()), &compressed_sz, 1);
  ASSERT_GT(compressed_sz, 0);
  const size_t map02_low_pc = 0x240200;
  std::copy(packed.begin(), packed.begin() + compressed_sz,
            fixture.bytes.begin() + map02_low_pc);
  for (int m = 0; m < 192; ++m) {
    fixture.Long(
        fixture.Entry(20).pc_address + m * 3,
        test::native_overworld::NativeDirectoryFixture::Snes(empty_stream_pc));
    fixture.Long(fixture.Entry(21).pc_address + m * 3,
                 test::native_overworld::NativeDirectoryFixture::Snes(
                     m == 0x02 ? map02_low_pc : empty_stream_pc));
  }
  fixture.Seal();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  handlers::OverworldWalkCommandHandler handler;

  const std::string points =
      "[{\"name\":\"north\",\"x\":4,\"y\":2},"
      "{\"name\":\"south\",\"x\":4,\"y\":6},"
      "{\"name\":\"west\",\"x\":4,\"y\":12},"
      "{\"name\":\"east\",\"x\":8,\"y\":12},"
      "{\"name\":\"field_a\",\"x\":4,\"y\":20},"
      "{\"name\":\"field_b\",\"x\":8,\"y\":20}]";
  auto run_json = [&](const std::vector<std::string>& extra,
                      std::string* raw_out = nullptr) -> nlohmann::json {
    std::vector<std::string> args = {
        "--map=0x02", "--min-cells=1", "--points=" + points,
        "--from=north,west,field_a", "--format=json"};
    args.insert(args.end(), extra.begin(), extra.end());
    std::string out;
    const absl::Status status = handler.Run(args, &rom, &out);
    EXPECT_TRUE(status.ok()) << status << "\n" << out;
    if (raw_out != nullptr)
      *raw_out = out;
    const auto doc = nlohmann::json::parse(out, nullptr, false);
    return doc.contains("Overworld Walk") ? doc["Overworld Walk"] : doc;
  };
  auto reachable = [](const nlohmann::json& walk, const std::string& name) {
    for (const auto& item : walk["items"]) {
      if (item["name"] == name)
        return item["reachable"].get<bool>();
    }
    return false;
  };

  // Control: omitted --body and --body=tile8 produce byte-identical output
  // with no extra "body" field.
  std::string default_raw;
  std::string tile8_raw;
  const auto def_walk = run_json({}, &default_raw);
  const auto t8_walk = run_json({"--body=tile8"}, &tile8_raw);
  EXPECT_EQ(default_raw, tile8_raw);
  EXPECT_EQ(def_walk, t8_walk);
  EXPECT_FALSE(def_walk.contains("body"));
  EXPECT_EQ(def_walk["walkable_types"],
            nlohmann::json::array({"00", "22", "48", "64", "65"}));
  EXPECT_TRUE(reachable(def_walk, "south"));
  EXPECT_TRUE(reachable(def_walk, "east"));
  EXPECT_TRUE(reachable(def_walk, "field_b"));

  // --body=link: $65 solid + 16x16 probes block both strips, field stays open.
  const auto link_walk = run_json({"--body=link"});
  EXPECT_EQ(link_walk["body"], "link");
  EXPECT_EQ(link_walk["walkable_types"],
            nlohmann::json::array({"00", "22", "48", "64"}));
  EXPECT_TRUE(reachable(link_walk, "north"));
  EXPECT_FALSE(reachable(link_walk, "south"));
  EXPECT_FALSE(reachable(link_walk, "east"));
  EXPECT_TRUE(reachable(link_walk, "field_b"));

  // Even with explicit --walkable including 65, --body=link keeps $65 solid.
  const auto link_explicit =
      run_json({"--body=link", "--walkable=00,22,48,64,65"});
  EXPECT_EQ(link_explicit["walkable_types"],
            nlohmann::json::array({"00", "22", "48", "64"}));
  EXPECT_FALSE(reachable(link_explicit, "south"));

  // --body=minish: $65 strip connects, 8px $23 strip stays blocked, field open.
  const auto minish_walk = run_json({"--body=minish"});
  EXPECT_EQ(minish_walk["body"], "minish");
  EXPECT_EQ(minish_walk["walkable_types"],
            nlohmann::json::array({"00", "22", "48", "64", "65"}));
  EXPECT_TRUE(reachable(minish_walk, "south"));
  EXPECT_FALSE(reachable(minish_walk, "east"));
  EXPECT_TRUE(reachable(minish_walk, "field_b"));

  // Invalid --body value returns InvalidArgument.
  std::string err_out;
  const absl::Status bad = handler.Run(
      {"--map=0x02", "--body=bogus", "--format=json"}, &rom, &err_out);
  EXPECT_EQ(bad.code(), absl::StatusCode::kInvalidArgument);
}

class OverworldWalkRomTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_path_ = test::FindOracleRomFixture();
    if (rom_path_.empty()) {
      GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
    }
    ASSERT_TRUE(rom_.LoadFromFile(rom_path_).ok());
  }

  nlohmann::json Run(const std::vector<std::string>& args,
                     absl::Status* status_out = nullptr) {
    handlers::OverworldWalkCommandHandler handler;
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    const auto status = handler.Run(all_args, &rom_, &output);
    if (status_out != nullptr) {
      *status_out = status;
    } else {
      EXPECT_TRUE(status.ok()) << status << "\n" << output;
    }
    auto json = nlohmann::json::parse(output, nullptr, false);
    if (json.is_object() && json.contains("Overworld Walk"))
      return json["Overworld Walk"];
    return json;
  }

  std::string rom_path_;
  Rom rom_;
};

TEST_F(OverworldWalkRomTest, FloodsWholeAreaFromAnyChildScreen) {
  const auto parent = Run({"--map=0x00"});
  ASSERT_TRUE(parent.is_object());
  const int cols = parent["grid_cells_w"].get<int>() / 64;
  const int rows = parent["grid_cells_h"].get<int>() / 64;
  ASSERT_EQ(parent["screens"].size(), static_cast<size_t>(cols * rows));
  EXPECT_GT(parent["listed_component_count"].get<int>(), 0);
  for (const auto& comp : parent["components"]) {
    EXPECT_GE(comp["cells"].get<int>(), 40);
    ASSERT_TRUE(comp.contains("edge_runs_tile8"));
    for (const char* side : {"N", "S", "W", "E"}) {
      EXPECT_TRUE(comp["edge_runs_tile8"][side].is_array());
    }
  }

  // Every child screen of the area yields the same flood.
  for (const auto& screen : parent["screens"]) {
    const auto child = Run({"--map=" + screen.get<std::string>()});
    EXPECT_EQ(child["parent"], parent["parent"]);
    EXPECT_EQ(child["components"], parent["components"]);
    EXPECT_EQ(child["items"], parent["items"]);
  }
}

TEST_F(OverworldWalkRomTest, BushesOnlyAddWalkableCells) {
  const auto plain = Run({"--map=0x00", "--min-cells=1"});
  const auto bushes = Run({"--map=0x00", "--min-cells=1", "--bushes"});
  int plain_cells = 0;
  int bush_cells = 0;
  for (const auto& c : plain["components"])
    plain_cells += c["cells"].get<int>();
  for (const auto& c : bushes["components"])
    bush_cells += c["cells"].get<int>();
  EXPECT_GT(plain_cells, 0);
  EXPECT_GE(bush_cells, plain_cells);
}

TEST_F(OverworldWalkRomTest, PointsAndFromReportReachability) {
  // Find an area with an entrance/exit that sits on walkable ground.
  std::string map;
  nlohmann::json seed;
  for (const char* candidate : {"0x00", "0x18", "0x2C", "0x40", "0x58"}) {
    const auto json = Run({std::string("--map=") + candidate});
    for (const auto& item : json["items"]) {
      if (!item["components"].empty()) {
        map = candidate;
        seed = item;
        break;
      }
    }
    if (!map.empty())
      break;
  }
  if (map.empty())
    GTEST_SKIP() << "No sampled area has an attached entrance/exit";

  // A named point on the same tile resolves to the same components.
  const std::string points =
      nlohmann::json::array(
          {{{"name", "start"}, {"x", seed["tile_x"]}, {"y", seed["tile_y"]}}})
          .dump();
  const auto json = Run({"--map=" + map, "--points=" + points, "--from=start"});
  bool saw_start = false;
  for (const auto& item : json["items"]) {
    if (item["name"] == "start") {
      saw_start = true;
      EXPECT_EQ(item["kind"], "point");
      EXPECT_EQ(item["components"], seed["components"]);
      EXPECT_EQ(item["reachable"], true);
    }
    if (item["name"] == seed["name"])
      EXPECT_EQ(item["reachable"], true);
  }
  EXPECT_TRUE(saw_start);
  EXPECT_TRUE(json.contains("unreachable_item_count"));

  // Entrances and exits are seeds by name too.
  const auto by_name =
      Run({"--map=" + map, "--from=" + seed["name"].get<std::string>()});
  EXPECT_EQ(by_name["from"], seed["name"]);

  absl::Status status;
  Run({"--map=" + map, "--from=nobody"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--map=0x00",
       "--points=[{\"name\":\"x\",\"x\":0,\"y\":0,\"map\":\"0x77\"}]"},
      &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--map=0x00", "--walkable=zz"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(OverworldWalkRomTest, PngOverlayMatchesAreaSize) {
  const auto out = test::UniqueTempPath("ow_walk", ".png");
  absl::Status status;
  const auto json = Run({"--map=0x00", "--png=" + out.string()}, &status);
  if (status.code() == absl::StatusCode::kUnimplemented) {
    GTEST_SKIP() << "PNG rendering is not built in: " << status;
  }
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(json["png"], "written");
  auto bytes = util::ReadBinaryFile(out.string());
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  auto image = util::DecodePng(*bytes);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->width, json["grid_cells_w"].get<int>() * 8);
  EXPECT_EQ(image->height, json["grid_cells_h"].get<int>() * 8);
  std::error_code ec;
  std::filesystem::remove(out, ec);
}

}  // namespace
}  // namespace yaze::cli
