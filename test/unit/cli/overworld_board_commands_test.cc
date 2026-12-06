#include "cli/handlers/game/overworld_board_commands.h"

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

class OverworldBoardRomTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_path_ = test::FindOracleRomFixture();
    if (rom_path_.empty()) {
      GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
    }
    ASSERT_TRUE(rom_.LoadFromFile(rom_path_).ok());
    out_ = test::UniqueTempPath("ow_board", ".png");
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove(out_, ec);
  }

  // Runs the board; returns the JSON body, or skips when PNG rendering is
  // not built in.
  nlohmann::json Run(const std::vector<std::string>& args,
                     absl::Status* status_out = nullptr) {
    handlers::OverworldBoardCommandHandler handler;
    std::string output;
    auto all_args = args;
    all_args.push_back("--out=" + out_.string());
    all_args.push_back("--format=json");
    const auto status = handler.Run(all_args, &rom_, &output);
    if (status_out != nullptr) {
      *status_out = status;
    } else {
      EXPECT_TRUE(status.ok()) << status << "\n" << output;
    }
    auto json = nlohmann::json::parse(output, nullptr, false);
    if (json.is_object() && json.contains("Overworld Board"))
      return json["Overworld Board"];
    return json;
  }

  bool RenderingMissing(const absl::Status& status) {
    return status.code() == absl::StatusCode::kUnimplemented;
  }

  util::PngImage ReadBoard() {
    auto bytes = util::ReadBinaryFile(out_.string());
    EXPECT_TRUE(bytes.ok()) << bytes.status();
    auto image = util::DecodePng(*bytes);
    EXPECT_TRUE(image.ok()) << image.status();
    return *image;
  }

  std::string rom_path_;
  std::filesystem::path out_;
  Rom rom_;
};

TEST_F(OverworldBoardRomTest, SameRomHasNoChanges) {
  absl::Status status;
  const auto json = Run({"--maps=0x00", "--before=" + rom_path_}, &status);
  if (RenderingMissing(status))
    GTEST_SKIP() << status;
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(json["changed_tile_count"], 0);
  EXPECT_EQ(json["pixel_only_tile_count"], 0);
  EXPECT_TRUE(json["changes"].empty());
  // Map 0x00 may be small or large; the board is two panels plus margins.
  const int cw = json["canvas_width"].get<int>();
  const int ch = json["canvas_height"].get<int>();
  EXPECT_EQ(json["board_width"], cw * 2 + 30);
  EXPECT_EQ(json["board_height"], ch + 40);
  const auto image = ReadBoard();
  EXPECT_EQ(image.width, cw * 2 + 30);
  EXPECT_EQ(image.height, ch + 40);
}

TEST_F(OverworldBoardRomTest, ChildScreensResolveToTheirArea) {
  absl::Status status;
  const auto parent = Run({"--maps=0x00", "--before-maps=0x00"}, &status);
  if (RenderingMissing(status))
    GTEST_SKIP() << status;
  ASSERT_TRUE(status.ok()) << status;
  if (parent["canvas_width"].get<int>() != 1024)
    GTEST_SKIP() << "Map 0x00 is not a large area in this fixture";
  const auto child = Run({"--maps=0x00,0x09", "--before-maps=0x01"});
  EXPECT_EQ(child["after_parents"], nlohmann::json::array({"0x00"}));
  EXPECT_EQ(child["before_parents"], nlohmann::json::array({"0x00"}));
  EXPECT_EQ(child["canvas_width"], 1024);
}

TEST_F(OverworldBoardRomTest, DifferentMapsListChangesInSetTilesShape) {
  // Two small screens side by side in one row, against the next pair over.
  // Fall back across a few candidates so the fixture's area sizes do not
  // matter.
  nlohmann::json json;
  bool ran = false;
  for (const auto& [after, before] :
       std::vector<std::pair<std::string, std::string>>{
           {"0x40", "0x00"}, {"0x42", "0x02"}, {"0x10", "0x50"}}) {
    absl::Status status;
    json = Run({"--maps=" + after, "--before-maps=" + before}, &status);
    if (RenderingMissing(status))
      GTEST_SKIP() << status;
    if (status.ok()) {
      ran = true;
      break;
    }
  }
  if (!ran)
    GTEST_SKIP() << "No sampled map pair shares a canvas shape";
  ASSERT_GT(json["changed_tile_count"].get<int>(), 0);
  ASSERT_FALSE(json["changes"].empty());
  for (const auto& change : json["changes"]) {
    EXPECT_TRUE(change.contains("map"));
    EXPECT_TRUE(change.contains("x"));
    EXPECT_TRUE(change.contains("y"));
    EXPECT_NE(change["before"], change["after"]);
  }
  EXPECT_LE(json["changes"].size(), 256u);

  // A crop limits the diff to its tiles.
  absl::Status status;
  const auto cropped =
      Run({"--maps=" + json["after_parents"][0].get<std::string>(),
           "--before-maps=" + json["before_parents"][0].get<std::string>(),
           "--crop=0,0,32,16", "--labels=old,new", "--highlight=fill"},
          &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_LE(cropped["changed_tile_count"].get<int>() +
                cropped["pixel_only_tile_count"].get<int>(),
            2);
  EXPECT_EQ(cropped["board_width"], 32 * 2 + 30);
  EXPECT_EQ(cropped["board_height"], 16 + 40);

  // Clean 2x vertical board with zero debug overlays on the art.
  const auto clean_v =
      Run({"--maps=" + json["after_parents"][0].get<std::string>(),
           "--before-maps=" + json["before_parents"][0].get<std::string>(),
           "--crop=0,0,32,16", "--scale=2", "--layout=vertical",
           "--highlight=none"},
          &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(clean_v["scale"], 2);
  EXPECT_EQ(clean_v["layout"], "vertical");
  EXPECT_EQ(clean_v["seams_drawn"], false);
  EXPECT_EQ(clean_v["board_width"], 32 * 2 + 20);
  EXPECT_EQ(clean_v["board_height"], 16 * 2 * 2 + 70);
}

TEST_F(OverworldBoardRomTest, RejectsBadArguments) {
  // Every check runs before any render, so these hold without PNG support.
  absl::Status status;
  Run({"--maps=0x00"}, &status);  // no before source
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--crop=0,0,99999,10"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--crop=1,2,3"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--highlight=glow"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--scale=5"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--layout=diagonal"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--seams=maybe"}, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00,0x40", "--before-maps=0x00"}, &status);  // two worlds
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  Run({"--maps=0x00", "--before-maps=0x00", "--before=" + out_.string()},
      &status);  // --out would overwrite --before
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

}  // namespace
}  // namespace yaze::cli
