// Pins the UI snapshot plan format that scripts/agents/ui_snapshot.py writes
// and the hidden service-mode runner (app/testing/ui_snapshot_tests.cc) reads.
#include "app/testing/ui_snapshot_plan.h"

#include <filesystem>
#include <string>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::test {
namespace {

using nlohmann::json;
using Kind = UiSnapshotStep::Kind;

std::string AbsoluteOutput() {
  return (std::filesystem::temp_directory_path() / "ui-snapshot-plan-test")
      .string();
}

std::string PlanWith(const json& steps) {
  return json{
      {"schema_version", 1}, {"output_dir", AbsoluteOutput()}, {"steps", steps}}
      .dump();
}

TEST(UiSnapshotPlanTest, ParsesEveryAction) {
  const json steps = json::array({
      {{"do", "wait_ready"}, {"timeout_ms", 5000}},
      {{"do", "window_size"}, {"width", 1600}, {"height", 1000}},
      {{"do", "theme"}, {"name", "Pure Black"}},
      {{"do", "interface_scale"}, {"value", 1.5}},
      {{"do", "editor"}, {"name", "Dungeon"}},
      {{"do", "drawer"}, {"name", "settings"}},
      {{"do", "status_bar"}, {"show", true}},
      {{"do", "click"}, {"ref", "##MainMenuBar/File"}},
      {{"do", "panel"}, {"id", "graphics.sheet_browser_v2"}},
      {{"do", "layout_preset"}, {"name", "Desktop Studio"}},
      {{"do", "sheet"}, {"id", 224}},
      {{"do", "room"}, {"id", 152}},
      {{"do", "wait_frames"}, {"frames", 30}},
      {{"do", "capture"},
       {"name", "settings-pure-black"},
       {"window", "##RightPanel"}},
  });
  json root = json::parse(PlanWith(steps));
  root["settle_frames"] = 4;
  const auto plan = ParseUiSnapshotPlan(root.dump());
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->output_dir, std::filesystem::path(AbsoluteOutput()));
  EXPECT_EQ(plan->settle_frames, 4);
  ASSERT_EQ(plan->steps.size(), 14u);
  EXPECT_EQ(plan->steps[0].kind, Kind::kWaitReady);
  EXPECT_EQ(plan->steps[0].timeout_ms, 5000);
  EXPECT_EQ(plan->steps[1].width, 1600);
  EXPECT_EQ(plan->steps[1].height, 1000);
  EXPECT_EQ(plan->steps[2].name, "Pure Black");
  EXPECT_FLOAT_EQ(plan->steps[3].value, 1.5f);
  EXPECT_EQ(plan->steps[4].kind, Kind::kEditor);
  EXPECT_EQ(plan->steps[5].kind, Kind::kDrawer);
  EXPECT_EQ(plan->steps[6].kind, Kind::kStatusBar);
  EXPECT_TRUE(plan->steps[6].show);
  EXPECT_EQ(plan->steps[7].ref, "##MainMenuBar/File");
  EXPECT_EQ(plan->steps[8].kind, Kind::kPanel);
  EXPECT_EQ(plan->steps[8].panel, "graphics.sheet_browser_v2");
  EXPECT_EQ(plan->steps[9].kind, Kind::kLayoutPreset);
  EXPECT_EQ(plan->steps[9].name, "Desktop Studio");
  EXPECT_EQ(plan->steps[10].kind, Kind::kSheet);
  EXPECT_EQ(plan->steps[10].sheet, 224);
  EXPECT_EQ(plan->steps[11].kind, Kind::kRoom);
  EXPECT_EQ(plan->steps[11].room, 152);
  EXPECT_EQ(plan->steps[12].frames, 30);
  EXPECT_EQ(plan->steps[13].kind, Kind::kCapture);
  EXPECT_EQ(plan->steps[13].action, "capture");
  EXPECT_EQ(plan->steps[13].window, "##RightPanel");
}

TEST(UiSnapshotPlanTest, RejectsBadPanelLayoutPresetSheetAndRoomSteps) {
  const auto capture = json{{"do", "capture"}, {"name", "full"}};
  EXPECT_FALSE(
      ParseUiSnapshotPlan(PlanWith(json::array({{{"do", "panel"}}, capture})))
          .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({{{"do", "panel"}, {"id", ""}}, capture})))
          .ok());
  EXPECT_FALSE(ParseUiSnapshotPlan(
                   PlanWith(json::array({{{"do", "layout_preset"}}, capture})))
                   .ok());
  EXPECT_FALSE(ParseUiSnapshotPlan(
                   PlanWith(json::array(
                       {{{"do", "layout_preset"}, {"name", ""}}, capture})))
                   .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({{{"do", "sheet"}, {"id", 256}}, capture})))
          .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({{{"do", "sheet"}, {"id", -1}}, capture})))
          .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({{{"do", "room"}, {"id", 0x400}}, capture})))
          .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({{{"do", "room"}, {"id", "0x98"}}, capture})))
          .ok());
}

TEST(UiSnapshotPlanTest, DefaultsWaitReadyTimeoutAndSettleFrames) {
  const auto plan = ParseUiSnapshotPlan(PlanWith(json::array(
      {{{"do", "wait_ready"}}, {{"do", "capture"}, {"name", "full"}}})));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->settle_frames, 12);
  EXPECT_EQ(plan->steps[0].timeout_ms, 120000);
  EXPECT_TRUE(plan->steps[1].window.empty());
}

TEST(UiSnapshotPlanTest, RejectsMalformedPlans) {
  const json capture = {{"do", "capture"}, {"name", "a"}};
  EXPECT_FALSE(ParseUiSnapshotPlan("not json").ok());
  EXPECT_FALSE(ParseUiSnapshotPlan(json{{"schema_version", 2},
                                        {"output_dir", AbsoluteOutput()},
                                        {"steps", json::array({capture})}}
                                       .dump())
                   .ok());
  EXPECT_FALSE(ParseUiSnapshotPlan(json{{"schema_version", 1},
                                        {"output_dir", "relative/dir"},
                                        {"steps", json::array({capture})}}
                                       .dump())
                   .ok());
  // A plan must capture something.
  EXPECT_FALSE(ParseUiSnapshotPlan(PlanWith(json::array({{{"do", "wait_frames"},
                                                          {"frames", 2}}})))
                   .ok());
}

TEST(UiSnapshotPlanTest, RejectsBadSteps) {
  const json capture = {{"do", "capture"}, {"name", "ok"}};
  const json bad_steps[] = {
      {{"do", "teleport"}},
      {{"do", "theme"}},
      {{"do", "drawer"}, {"name", "sidebar"}},
      {{"do", "interface_scale"}, {"value", 3.0}},
      {{"do", "window_size"}, {"width", 10}, {"height", 1000}},
      {{"do", "wait_frames"}, {"frames", 0}},
      {{"do", "click"}},
      {{"do", "status_bar"}},
      {{"do", "status_bar"}, {"show", 1}},
      {{"do", "capture"}, {"name", "../escape"}},
      {{"do", "capture"}, {"name", "sub/dir"}},
  };
  for (const json& bad : bad_steps) {
    EXPECT_FALSE(
        ParseUiSnapshotPlan(PlanWith(json::array({bad, capture}))).ok())
        << bad.dump();
  }
}

TEST(UiSnapshotPlanTest, RejectsRepeatedCaptureNames) {
  const json capture = {{"do", "capture"}, {"name", "same"}};
  const auto plan =
      ParseUiSnapshotPlan(PlanWith(json::array({capture, capture})));
  ASSERT_FALSE(plan.ok());
  EXPECT_NE(std::string(plan.status().message()).find("repeats"),
            std::string::npos);
}

}  // namespace
}  // namespace yaze::test
