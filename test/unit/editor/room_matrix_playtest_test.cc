// Room Matrix playtest overlay: heat tint and tooltip source, no ImGui frame.

#include "app/editor/dungeon/workspace/room_matrix_playtest.h"

#include <cmath>

#include <gtest/gtest.h>

#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "zelda3/playtest/playtest_report.h"

namespace yaze::editor {
namespace {

zelda3::playtest::PlaytestReport Report() {
  auto parsed = zelda3::playtest::PlaytestReport::Parse(R"({
    "schema": "oos.playtest_report.v1", "rom_sha256": "abc", "runs": 1,
    "locations": [
      {"scope": "room", "id": 32, "metrics": {"deaths": 3}},
      {"scope": "room", "id": 33, "metrics": {"deaths": 1}},
      {"scope": "area", "id": 34, "metrics": {"deaths": 9}}
    ],
    "markers": []})");
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return *parsed;
}

TEST(RoomMatrixPlaytestOverlayTest, DisabledOverlayHasNoReportAndNoHeat) {
  RoomMatrixPlaytestOverlay overlay;
  overlay.LoadForTest(Report());
  EXPECT_EQ(overlay.report(), nullptr);
  EXPECT_DOUBLE_EQ(overlay.Heat(32), 0.0);
}

TEST(RoomMatrixPlaytestOverlayTest,
     HotRoomsMoveTowardRedAndUnseenRoomsKeepTheirColor) {
  RoomMatrixPlaytestOverlay overlay;
  overlay.SetReportPath("/no/such/playtest_report.json");
  overlay.SetEnabled(true);
  EXPECT_FALSE(overlay.error().empty());
  overlay.LoadForTest(Report());
  ASSERT_NE(overlay.report(), nullptr);

  const ImU32 base = IM_COL32(40, 120, 200, 255);
  EXPECT_EQ(overlay.Tint(500, base), base);
  const ImVec4 heat =
      gui::ThemeManager::Get().GetCurrentTheme().agent.status_error;
  auto distance = [&heat](ImU32 color) {
    const ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
    return std::abs(c.x - heat.x) + std::abs(c.y - heat.y) +
           std::abs(c.z - heat.z);
  };
  EXPECT_LT(distance(overlay.Tint(32, base)), distance(overlay.Tint(33, base)));
  EXPECT_LT(distance(overlay.Tint(33, base)), distance(base));
}

TEST(RoomMatrixPlaytestOverlayTest, MetricChoiceChangesWhichRoomsAreHot) {
  RoomMatrixPlaytestOverlay overlay;
  overlay.SetReportPath("/no/such/playtest_report.json");
  overlay.SetEnabled(true);
  overlay.LoadForTest(Report());
  overlay.SetMetric("lag_pct");
  EXPECT_DOUBLE_EQ(overlay.Heat(32), 0.0);
  overlay.SetMetric("deaths");
  EXPECT_DOUBLE_EQ(overlay.Heat(32), 1.0);
  EXPECT_NEAR(overlay.Heat(33), 1.0 / 3.0, 1e-9);
}

}  // namespace
}  // namespace yaze::editor
