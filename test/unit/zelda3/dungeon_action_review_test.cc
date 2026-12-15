#include "zelda3/dungeon/dungeon_action_review.h"

#include "gtest/gtest.h"

namespace yaze::zelda3 {
namespace {
WallJointInspectResult Fixture(int x = 12, int y = 16) {
  WallJointInspectResult trace;
  trace.tile_x = x;
  trace.tile_y = y;
  trace.upper_name = "Floor";
  trace.lower_name = "Collision";
  trace.effective_writer.emplace();
  trace.effective_writer->object_id = 0x05D;
  trace.effective_writer->class_label = "Thick rail";
  trace.effective_writer->object_index = 7;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (x + dx >= 64 || y + dy >= 64)
        continue;
      auto& cell = trace.neighbors.emplace_back();
      cell.tile_x = x + dx;
      cell.tile_y = y + dy;
      cell.lower_attr = 1;
      cell.upper_attr = dx < 0 || dy < 0 ? 2 : 0;
      cell.bg1_word = 0x08E5;
      cell.bg2_word = 0x0100;
      cell.final_object_id = 0x05D;
    }
  }
  return trace;
}

TEST(DungeonActionReviewTest,
     RequiresPlannedStepsAndRejectsOutsideCoordinates) {
  DungeonActionPlan plan;
  EXPECT_FALSE(ValidateActionPlan(plan).ok());
  for (auto stage :
       {ActionStage::Approach, ActionStage::Cue, ActionStage::Contact,
        ActionStage::WrongTry, ActionStage::Return})
    plan.points[static_cast<size_t>(stage)] = {12, 16};
  EXPECT_TRUE(ValidateActionPlan(plan).ok());
  plan.points[static_cast<size_t>(ActionStage::Protect)] = {64, 5};
  EXPECT_FALSE(ValidateActionPlan(plan).ok());
  plan.points[static_cast<size_t>(ActionStage::Protect)] = {-1, 5};
  EXPECT_FALSE(ValidateActionPlan(plan).ok());
}

TEST(DungeonActionReviewTest, PreservesRailIdentityAndShortPayloadWarning) {
  auto trace = Fixture();
  trace.effective_writer->role_group = "Other";
  trace.effective_writer->class_label = "2x4 Class";
  trace.unmodeled = true;
  trace.unmodeled_reason =
      "Single-tile fallback. Profile supplies 8 of 15 required words.";
  const auto sample = AssessActionSample(ActionStage::Contact, trace, false);
  EXPECT_NE(sample.owner.find("Thick rail"), std::string::npos);
  EXPECT_EQ(sample.assessment, trace.unmodeled_reason);
  trace.effective_writer->class_label = "Custom Class";
  trace.unmodeled = false;
  const auto repaired = AssessActionSample(ActionStage::Contact, trace, false);
  EXPECT_EQ(repaired.owner, sample.owner);
  EXPECT_NE(repaired.assessment, sample.assessment);
}

TEST(DungeonActionReviewTest, UsesTwoByTwoAndKeepsBothCollisionPlanes) {
  auto trace = Fixture();
  auto upper = AssessActionSample(ActionStage::Approach, trace, false);
  auto lower = AssessActionSample(ActionStage::Approach, trace, true);
  ASSERT_EQ(upper.cells.size(), 4u);
  EXPECT_EQ(upper.solid_cells, 0);
  EXPECT_EQ(lower.solid_cells, 4);
  EXPECT_EQ(upper.cells, lower.cells);
  EXPECT_EQ(upper.cells.front().x, 12);
  EXPECT_EQ(upper.cells.back().y, 17);
  EXPECT_EQ(upper.attribute, "Floor");
  EXPECT_EQ(lower.attribute, "Collision");
  trace.neighbors.back().upper_attr = 8;
  EXPECT_NE(AssessActionSample(ActionStage::WrongTry, trace, false)
                .assessment.find("Special terrain"),
            std::string::npos);
}

TEST(DungeonActionReviewTest, ReportsDoorAndDoesNotClaimTraversal) {
  auto trace = Fixture();
  auto& door = *trace.effective_writer;
  door.object_id = -1;
  door.door_index = 2;
  door.door_type = 8;
  door.door_direction = 1;
  door.door_name = "Shutter";
  auto sample = AssessActionSample(ActionStage::Contact, trace, false);
  EXPECT_EQ(sample.owner, "Shutter");
  EXPECT_EQ(sample.writer_index, 2);
  EXPECT_EQ(sample.door_direction, 1);
  EXPECT_NE(sample.assessment.find("reverse entry"), std::string::npos);
  trace.neighbors.back().unmodeled = true;
  EXPECT_NE(AssessActionSample(ActionStage::Contact, trace, false)
                .assessment.find("Unmodeled"),
            std::string::npos);
}

TEST(DungeonActionReviewTest,
     RailAndSeparateCeilingHaveIndependentComparisons) {
  auto rail = Fixture();
  auto ceiling = Fixture(30, 25);
  ceiling.effective_writer->object_id = 0x0C0;
  ceiling.effective_writer->class_label = "Ceiling";
  DungeonActionReview before{
      5,
      false,
      {AssessActionSample(ActionStage::Contact, rail, false),
       AssessActionSample(ActionStage::Protect, ceiling, false)}};
  auto after = before;
  after.samples.front().cells.back().bg1 ^= 1;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Contact),
            ActionComparison::Changed);
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect),
            ActionComparison::Unchanged);
  after.samples.back().cells.front().lower = 3;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect),
            ActionComparison::Changed);
  after.room++;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect),
            ActionComparison::Unpaired);
}

TEST(DungeonActionReviewTest, ColumnPaletteDoesNotHidePriorityOrCollision) {
  DungeonActionReview before{
      0xBC,
      false,
      {AssessActionSample(ActionStage::Contact, Fixture(), false)}};
  before.samples[0].cells[0].bg1 = 0x28E7;
  auto after = before;
  auto& cell = after.samples[0].cells[0];
  cell.bg1 = 0x2CE7;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Contact),
            ActionComparison::TilePaletteOnly);
  for (int extra : {1, 0x2000, 0x4000, 0x8000}) {
    cell.bg1 = 0x2CE7 ^ extra;
    EXPECT_EQ(CompareActionSample(before, after, ActionStage::Contact),
              ActionComparison::Changed);
  }
  cell.bg1 = 0x2CE7;
  cell.upper ^= 1;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Contact),
            ActionComparison::Changed);
}

TEST(DungeonActionReviewTest, CompiledKitDoesNotMaskCeilingCollisionChange) {
  DungeonActionReview before{
      0xCE,
      false,
      {AssessActionSample(ActionStage::Protect, Fixture(), false)}};
  before.samples[0].kit_source = "project_wall_profiles";
  auto after = before;
  after.samples[0].kit_source = "compiled_wkpm";
  std::vector<std::string> fields;
  CompareActionSample(before, after, ActionStage::Protect, &fields);
  EXPECT_EQ(fields, std::vector<std::string>{"kit source"});
  for (auto& cell : after.samples[0].cells)
    cell.upper ^= 1;
  CompareActionSample(before, after, ActionStage::Protect, &fields);
  EXPECT_EQ(fields,
            (std::vector<std::string>{"upper collision", "kit source"}));
  after.lower = true;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect, &fields),
            ActionComparison::Unpaired);
  EXPECT_TRUE(fields.empty());
}

TEST(DungeonActionReviewTest, IncompleteAndMovedSamplesCannotClaimProtection) {
  const auto edge =
      AssessActionSample(ActionStage::Protect, Fixture(63, 63), false);
  ASSERT_EQ(edge.cells.size(), 1u);
  DungeonActionReview before{3, false, {edge}};
  EXPECT_EQ(CompareActionSample(before, before, ActionStage::Protect),
            ActionComparison::Unpaired);
  before.samples[0] =
      AssessActionSample(ActionStage::Protect, Fixture(), false);
  auto after = before;
  after.samples[0].point.x++;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect),
            ActionComparison::Unpaired);
  after = before;
  after.lower = true;
  EXPECT_EQ(CompareActionSample(before, after, ActionStage::Protect),
            ActionComparison::Unpaired);
}
}  // namespace
}  // namespace yaze::zelda3
