// Pins the UI snapshot plan format that scripts/agents/ui_snapshot.py writes
// and the hidden service-mode runner (app/testing/ui_snapshot_tests.cc) reads.
#include "app/testing/ui_snapshot_plan.h"
#include "app/testing/ui_snapshot_tests.h"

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

TEST(UiSnapshotPlanTest, SupportsDividerResetAndWheelWhilePainting) {
  json steps = json::array({
      {{"do", "pointer"}, {"name", "double_click"}, {"x", 481}, {"y", 401}},
      {{"do", "pointer"}, {"name", "wheel_up"}, {"x", 600}, {"y", 400}},
      {{"do", "pointer"}, {"name", "down"}, {"x", 150}, {"y", 300}},
      {{"do", "pointer"}, {"name", "wheel_down"}, {"x", 150}, {"y", 300}},
      {{"do", "pointer"}, {"name", "up"}, {"x", 150}, {"y", 300}},
      {{"do", "capture"}, {"name", "released"}},
  });
  EXPECT_TRUE(ParseUiSnapshotPlan(PlanWith(steps)).ok());
  steps[3]["name"] = "double_click";
  EXPECT_FALSE(ParseUiSnapshotPlan(PlanWith(steps)).ok());
}

TEST(UiSnapshotPlanTest, SupportsCanvasDragWithIntermediateCaptureAndUndo) {
  const auto plan = ParseUiSnapshotPlan(PlanWith(json::array({
      {{"do", "pointer"}, {"name", "click"}, {"x", 800}, {"y", 400}},
      {{"do", "pointer"},
       {"name", "down"},
       {"room", 100},
       {"x", 248},
       {"y", 104}},
      {{"do", "pointer"},
       {"name", "move"},
       {"room", 100},
       {"x", 232},
       {"y", 104}},
      {{"do", "capture"}, {"name", "during-drag"}},
      {{"do", "pointer"},
       {"name", "up"},
       {"room", 100},
       {"x", 232},
       {"y", 104}},
      {{"do", "shortcut"}, {"name", "undo"}},
      {{"do", "shortcut"}, {"name", "redo"}},
      {{"do", "shortcut"}, {"name", "save"}},
  })));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->steps[0].room, -1);
  EXPECT_EQ(plan->steps[1].kind, Kind::kPointer);
  EXPECT_EQ(plan->steps[1].room, 100);
  EXPECT_EQ(plan->steps[2].x, 232);
  EXPECT_EQ(plan->steps[2].y, 104);
  EXPECT_EQ(plan->steps[5].kind, Kind::kShortcut);
}

TEST(UiSnapshotPlanTest, RejectsMissingReleaseAndOutOfBoundsInputs) {
  for (const auto& step : json::array({
           {{"do", "pointer"}, {"name", "down"}, {"x", 1}, {"y", 1}},
           {{"do", "pointer"}, {"name", "up"}, {"x", 1}, {"y", 1}},
           {{"do", "pointer"}, {"name", "tap"}, {"x", 1}, {"y", 1}},
           {{"do", "pointer"},
            {"name", "click"},
            {"room", 100},
            {"x", 512},
            {"y", 1}},
           {{"do", "shortcut"}, {"name", "run"}},
           {{"do", "shortcut"}, {"name", "space_down"}},
           {{"do", "shortcut"}, {"name", "space_up"}},
       })) {
    EXPECT_FALSE(ParseUiSnapshotPlan(
                     PlanWith(json::array(
                         {step, {{"do", "capture"}, {"name", "after"}}})))
                     .ok())
        << step.dump();
  }
}

TEST(UiSnapshotPlanTest, OnlyThePresentedRequestSuppliesTiming) {
  int room = 1, other = 2;
  int presented = 0;
  UiPreviewTiming::Start();
  UiPreviewTiming::OnPresentedFrame([&] { ++presented; });
  UiPreviewTiming::Begin("palette", &room, 2);
  UiPreviewTiming::Drawn(&other, 2);
  UiPreviewTiming::AfterPresent();
  UiPreviewTiming::Begin("palette", &room, 3);
  UiPreviewTiming::Drawn(&room, 2);
  UiPreviewTiming::AfterPresent();
  UiPreviewTiming::Drawn(&room, 3);
  UiPreviewTiming::AfterPresent();
  UiPreviewTiming::AfterPresent();
  const auto result = UiPreviewTiming::Stop();
  UiPreviewTiming::AfterPresent();
  EXPECT_EQ(presented, 4);
  ASSERT_EQ(result.samples.size(), 1u);
  EXPECT_EQ(result.samples.front().choice, 3);
  EXPECT_EQ(result.skipped, 1);
}

TEST(UiSnapshotPlanTest, AllowsComparingAnUncommittedPreview) {
  const auto plan = ParseUiSnapshotPlan(PlanWith(json::array({
      {{"do", "shortcut"}, {"name", "space_down"}},
      {{"do", "capture"}, {"name", "original"}},
      {{"do", "shortcut"}, {"name", "space_up"}},
      {{"do", "shortcut"}, {"name", "escape"}},
  })));
  ASSERT_TRUE(plan.ok()) << plan.status();
}

TEST(UiSnapshotPlanTest, VerifiedStampRequiresMapAndReleasedPointer) {
  const json stamp = {{"do", "pointer"},
                      {"name", "verified_stamp"},
                      {"map", 161},
                      {"x", 88},
                      {"y", 104}};
  const json shot = {{"do", "capture"}, {"name", "formation-first"}};
  ASSERT_TRUE(ParseUiSnapshotPlan(PlanWith(json::array({stamp, shot}))).ok());
  auto invalid = stamp;
  invalid.erase("map");
  EXPECT_FALSE(
      ParseUiSnapshotPlan(PlanWith(json::array({invalid, shot}))).ok());
  const json down = {{"do", "pointer"}, {"name", "down"}, {"x", 1}, {"y", 2}};
  auto up = down;
  up["name"] = "up";
  EXPECT_FALSE(
      ParseUiSnapshotPlan(PlanWith(json::array({down, stamp, up, shot}))).ok());
}

TEST(UiSnapshotPlanTest, MapInspectionUsesBoundedLocalCoordinates) {
  const auto plan = ParseUiSnapshotPlan(PlanWith(json::array({
      {{"do", "map"}, {"id", 144}, {"tile_x", 31}, {"tile_y", 3}},
      {{"do", "pointer"},
       {"name", "click"},
       {"map", 144},
       {"x", 504},
       {"y", 56}},
      {{"do", "pointer"},
       {"name", "right_click"},
       {"map", 97},
       {"x", 92},
       {"y", 20}},
      {{"do", "capture"}, {"name", "lagoon"}},
  })));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->steps[0].kind, Kind::kMap);
  EXPECT_EQ(plan->steps[1].map, 144);
  EXPECT_EQ(plan->steps[1].room, -1);
  EXPECT_EQ(plan->steps[2].name, "right_click");
  EXPECT_EQ(plan->steps[2].map, 97);
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({
              {{"do", "pointer"}, {"name", "down"}, {"x", 91}, {"y", 20}},
              {{"do", "pointer"},
               {"name", "right_click"},
               {"x", 92},
               {"y", 20}},
              {{"do", "pointer"}, {"name", "up"}, {"x", 92}, {"y", 20}},
              {{"do", "capture"}, {"name", "invalid"}},
          })))
          .ok());
  for (const auto& step : json::array({
           {{"do", "map"}, {"id", 192}},
           {{"do", "map"}, {"id", 144}, {"tile_x", 32}, {"tile_y", 3}},
           {{"do", "pointer"},
            {"name", "click"},
            {"map", 0},
            {"room", 0},
            {"x", 1},
            {"y", 1}},
           {{"do", "pointer"},
            {"name", "move"},
            {"map", 0},
            {"x", 512},
            {"y", 1}},
       })) {
    EXPECT_FALSE(ParseUiSnapshotPlan(
                     PlanWith(json::array(
                         {step, {{"do", "capture"}, {"name", "bad-map"}}})))
                     .ok());
  }
}

TEST(UiSnapshotPlanTest, FocusedSourceUsesWorkbenchLabelsAndBoundedPixels) {
  const json capture = {{"do", "capture"}, {"name", "source"}};
  const json tile = {{"do", "tile16"}, {"id", 1687}, {"quadrant", 1}};
  const json pixel = {{"do", "pointer"},
                      {"name", "click"},
                      {"source", true},
                      {"x", 1},
                      {"y", 2}};
  auto plan =
      ParseUiSnapshotPlan(PlanWith(json::array({tile, pixel, capture})));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->steps.front().kind, Kind::kTile16);
  EXPECT_EQ(plan->steps.front().tile16, 1687);
  EXPECT_EQ(plan->steps.front().quadrant, 1);
  EXPECT_TRUE(plan->steps[1].source);
  for (auto bad : {json{{"id", -1}}, json{{"id", 65536}}, json{{"quadrant", 0}},
                   json{{"quadrant", 5}}}) {
    auto invalid = tile;
    invalid.update(bad);
    EXPECT_FALSE(
        ParseUiSnapshotPlan(PlanWith(json::array({invalid, capture}))).ok());
  }
  for (auto bad : {json{{"x", 8}}, json{{"y", -1}}, json{{"map", 97}},
                   json{{"room", 100}}, json{{"source", 1}}}) {
    auto invalid = pixel;
    invalid.update(bad);
    EXPECT_FALSE(
        ParseUiSnapshotPlan(PlanWith(json::array({invalid, capture}))).ok());
  }
}

TEST(UiSnapshotPlanTest, GraphicsBaselinePrecedesInputAndCannotBeReplaced) {
  const json baseline = {{"do", "graphics_baseline"}};
  const json capture = {{"do", "capture"}, {"name", "source"}};
  const auto plan =
      ParseUiSnapshotPlan(PlanWith(json::array({baseline, capture})));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->steps[0].kind, Kind::kGraphicsBaseline);
  EXPECT_FALSE(
      ParseUiSnapshotPlan(PlanWith(json::array({baseline, baseline, capture})))
          .ok());
  EXPECT_FALSE(
      ParseUiSnapshotPlan(
          PlanWith(json::array({
              {{"do", "pointer"}, {"name", "down"}, {"x", 91}, {"y", 20}},
              baseline,
              {{"do", "pointer"}, {"name", "up"}, {"x", 92}, {"y", 20}},
              capture,
          })))
          .ok());
}

TEST(UiSnapshotPlanTest, ExplicitFloatingPanelRequiresBooleanFlags) {
  const json capture = {{"do", "capture"}, {"name", "layout"}};
  json panel = {{"do", "panel"},
                {"id", "overworld.tile16_editor"},
                {"floating", true},
                {"pinned", true}};
  const auto plan =
      ParseUiSnapshotPlan(PlanWith(json::array({panel, capture})));
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_TRUE(plan->steps.front().floating);
  EXPECT_TRUE(plan->steps.front().pinned);
  panel["floating"] = "false";
  EXPECT_FALSE(
      ParseUiSnapshotPlan(PlanWith(json::array({panel, capture}))).ok());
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
