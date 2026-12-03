// z3ed playtest-report: hotspots and per-place cards from an
// oos.playtest_report.v1 file, without a ROM.

#include "cli/handlers/game/playtest_report_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using ::testing::HasSubstr;

constexpr char kReport[] = R"({
  "schema": "oos.playtest_report.v1", "rom_sha256": "ABCDEF", "runs": 2,
  "locations": [
    {"scope": "room", "id": 32, "metrics": {"deaths": 2, "visits": 3, "seconds": 40}},
    {"scope": "room", "id": 88, "metrics": {"deaths": 1}},
    {"scope": "area", "id": 35, "metrics": {"deaths": 5}}
  ],
  "markers": [{"dt": 1.0, "text": "door softlock", "scope": "room", "loc": 32}]
})";

nlohmann::json Unwrap(const nlohmann::json& json) {
  if (json.contains("schema_version")) {
    return json;
  }
  for (const auto& [key, value] : json.items()) {
    if (value.is_object() && value.contains("schema_version")) {
      return value;
    }
  }
  return json;
}

class PlaytestReportCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = yaze::test::UniqueTempPath("playtest_report");
    fs::create_directories(dir_);
    report_ = dir_ / "report.json";
    std::ofstream(report_, std::ios::binary | std::ios::trunc) << kReport;
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  absl::Status Run(std::vector<std::string> args, std::string* output) {
    args.insert(args.begin(), "--report=" + report_.string());
    handlers::PlaytestReportCommandHandler handler;
    return handler.Run(args, nullptr, output);
  }

  fs::path dir_;
  fs::path report_;
};

TEST_F(PlaytestReportCommandTest, ListsWorstPlacesForTheDefaultMetric) {
  std::string output;
  ASSERT_TRUE(Run({}, &output).ok()) << output;
  const auto doc = Unwrap(nlohmann::json::parse(output));
  EXPECT_EQ(doc.at("metric"), "deaths");
  ASSERT_EQ(doc.at("places").size(), 3u);
  EXPECT_EQ(doc.at("places")[0].at("scope"), "area");
  EXPECT_EQ(doc.at("places")[0].at("id"), 35);
  EXPECT_EQ(doc.at("places")[1].at("id"), 32);
}

TEST_F(PlaytestReportCommandTest, ScopeAndTopNarrowTheList) {
  std::string output;
  ASSERT_TRUE(Run({"--scope=room", "--top=1"}, &output).ok()) << output;
  const auto doc = Unwrap(nlohmann::json::parse(output));
  ASSERT_EQ(doc.at("places").size(), 1u);
  EXPECT_EQ(doc.at("places")[0].at("id"), 32);
}

TEST_F(PlaytestReportCommandTest, CardForOnePlaceHasMetricsHeatAndLines) {
  std::string output;
  ASSERT_TRUE(Run({"--scope=room", "--id=0x20"}, &output).ok()) << output;
  const auto doc = Unwrap(nlohmann::json::parse(output));
  EXPECT_EQ(doc.at("observed"), "true");
  EXPECT_EQ(doc.at("metrics").at("deaths"), 2);
  EXPECT_DOUBLE_EQ(doc.at("heat").get<double>(), 1.0);
  EXPECT_THAT(doc.at("card").dump(), HasSubstr("Deaths: 2"));
  EXPECT_THAT(doc.at("card").dump(), HasSubstr("door softlock"));
}

TEST_F(PlaytestReportCommandTest, UnobservedPlaceIsReportedNotAnError) {
  std::string output;
  ASSERT_TRUE(Run({"--scope=room", "--id=0x1FF"}, &output).ok()) << output;
  const auto doc = Unwrap(nlohmann::json::parse(output));
  EXPECT_EQ(doc.at("observed"), "false");
  EXPECT_DOUBLE_EQ(doc.at("heat").get<double>(), 0.0);
}

TEST_F(PlaytestReportCommandTest, RomShaComparisonIsCaseInsensitive) {
  std::string output;
  ASSERT_TRUE(Run({"--rom-sha=abcdef"}, &output).ok()) << output;
  EXPECT_EQ(Unwrap(nlohmann::json::parse(output)).at("rom_match"), "true");
  output.clear();
  ASSERT_TRUE(Run({"--rom-sha=000000"}, &output).ok()) << output;
  EXPECT_EQ(Unwrap(nlohmann::json::parse(output)).at("rom_match"), "false");
}

TEST_F(PlaytestReportCommandTest, BadArgumentsAndFilesFail) {
  std::string output;
  EXPECT_FALSE(Run({"--scope=hall"}, &output).ok());
  EXPECT_FALSE(Run({"--id=0x20"}, &output).ok());
  EXPECT_FALSE(Run({"--top=0"}, &output).ok());
  handlers::PlaytestReportCommandHandler handler;
  EXPECT_FALSE(handler.Run({}, nullptr, &output).ok());
  EXPECT_FALSE(
      handler.Run({"--report=/no/such/file.json"}, nullptr, &output).ok());
}

}  // namespace
}  // namespace yaze::cli
