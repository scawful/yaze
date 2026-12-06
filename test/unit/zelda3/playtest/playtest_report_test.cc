#include "zelda3/playtest/playtest_report.h"

#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace yaze::zelda3::playtest {
namespace {

using ::testing::Contains;
using ::testing::HasSubstr;

constexpr char kReport[] = R"({
  "schema": "oos.playtest_report.v1",
  "rom_sha256": "abc",
  "runs": 3,
  "locations": [
    {"scope": "room", "id": 32, "metrics": {"deaths": 2, "hp_lost": 6, "visits": 4, "seconds": 61.5}},
    {"scope": "room", "id": 88, "metrics": {"deaths": 1, "survey_failures": 1}},
    {"scope": "room", "id": 12, "metrics": {"lag_pct": 8.0}},
    {"scope": "area", "id": 35, "metrics": {"deaths": 4, "route_visits": 1}}
  ],
  "markers": [
    {"dt": 2.0, "text": "door softlock", "scope": "room", "loc": 32},
    {"dt": 3.0, "text": "elsewhere", "scope": "area", "loc": 35}
  ]
})";

PlaytestReport Load() {
  auto parsed = PlaytestReport::Parse(kReport);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return *parsed;
}

TEST(PlaytestReportTest, ParsesPlacesMetricsAndMarkers) {
  const PlaytestReport report = Load();
  EXPECT_EQ(report.rom_sha256(), "abc");
  EXPECT_EQ(report.runs(), 3);
  ASSERT_EQ(report.places().size(), 4u);
  const PlaytestPlace* room = report.Find(PlaytestScope::kRoom, 32);
  ASSERT_NE(room, nullptr);
  EXPECT_DOUBLE_EQ(room->Metric("deaths"), 2.0);
  EXPECT_DOUBLE_EQ(room->Metric("missing"), 0.0);
  EXPECT_EQ(report.Find(PlaytestScope::kArea, 32), nullptr);
  EXPECT_EQ(report.MarkersAt(PlaytestScope::kRoom, 32).size(), 1u);
  EXPECT_TRUE(report.MarkersAt(PlaytestScope::kRoom, 35).empty());
}

TEST(PlaytestReportTest, RejectsWrongSchemaAndBadLocations) {
  EXPECT_FALSE(PlaytestReport::Parse("not json").ok());
  EXPECT_FALSE(PlaytestReport::Parse(R"({"schema":"other"})").ok());
  EXPECT_FALSE(
      PlaytestReport::Parse(
          R"({"schema":"oos.playtest_report.v1","locations":[{"scope":"hall","id":1}]})")
          .ok());
  EXPECT_FALSE(PlaytestReport::LoadFromFile("/no/such/report.json").ok());
}

TEST(PlaytestReportTest, TopOrdersWorstFirstAndFiltersScope) {
  const PlaytestReport report = Load();
  const auto top = report.Top("deaths", 10);
  ASSERT_EQ(top.size(), 3u);
  EXPECT_EQ(top[0]->scope, PlaytestScope::kArea);
  EXPECT_EQ(top[1]->id, 32);
  const auto rooms = report.Top("deaths", 1, PlaytestScope::kRoom);
  ASSERT_EQ(rooms.size(), 1u);
  EXPECT_EQ(rooms[0]->id, 32);
  EXPECT_TRUE(report.Top("tripwires", 5).empty());
}

TEST(PlaytestReportTest, HeatFoldsRiskMetricsPerScope) {
  const PlaytestReport report = Load();
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kRoom, 32), 1.0);  // most deaths
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kRoom, 88),
                   1.0);  // the only survey failure
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kRoom, 12),
                   0.8);  // lag 8% of the 10% cap
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kArea, 35), 1.0);
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kRoom, 999), 0.0);
  EXPECT_DOUBLE_EQ(report.Heat(PlaytestScope::kRoom, 88, "deaths"), 0.5);
}

TEST(PlaytestReportTest, CardLinesDescribeWhatWasObserved) {
  const PlaytestReport report = Load();
  const auto lines = report.CardLines(PlaytestScope::kRoom, 32);
  EXPECT_THAT(lines, Contains(HasSubstr("4 visit(s)")));
  EXPECT_THAT(lines, Contains("Deaths: 2"));
  EXPECT_THAT(lines, Contains("HP lost: 6"));
  EXPECT_THAT(lines, Contains("Note: door softlock"));
  EXPECT_THAT(report.CardLines(PlaytestScope::kArea, 35),
              Contains("On the earned route"));
  EXPECT_TRUE(report.CardLines(PlaytestScope::kRoom, 999).empty());
}

}  // namespace
}  // namespace yaze::zelda3::playtest
