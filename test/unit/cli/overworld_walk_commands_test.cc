#include "cli/handlers/game/overworld_walk_commands.h"

#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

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
  for (const auto& comp : parent["components"])
    EXPECT_GE(comp["cells"].get<int>(), 40);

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
