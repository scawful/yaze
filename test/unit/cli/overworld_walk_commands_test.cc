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

// Builds a grid from rows of '.', '#', and 'b' (open, blocked, bush).
WalkGrid Grid(const std::vector<std::string>& rows) {
  WalkGrid grid;
  grid.height = static_cast<int>(rows.size());
  grid.width = static_cast<int>(rows.front().size());
  for (const auto& row : rows) {
    for (char c : row) {
      grid.cells.push_back(c == '.'   ? kWalkOpen
                           : c == 'b' ? kWalkBush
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
