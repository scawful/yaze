#include "zelda3/dungeon/dungeon_action_review.h"

#include <algorithm>
#include <utility>

#include "absl/strings/str_format.h"
#include "util/macro.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {
bool Missing(ActionPoint point) {
  return point == ActionPoint{};
}
bool Optional(ActionStage stage) {
  return stage == ActionStage::Protect || stage == ActionStage::Recovery;
}
}  // namespace

absl::Status ValidateActionPlan(const DungeonActionPlan& plan) {
  for (size_t i = 0; i < plan.points.size(); ++i) {
    const auto point = plan.points[i];
    if (Optional(static_cast<ActionStage>(i)) && Missing(point))
      continue;
    if (point.x < 0 || point.y < 0 || point.x >= 64 || point.y >= 64)
      return absl::InvalidArgumentError(
          absl::StrFormat("Set %s to a Tile8 cell in 0..63", kActionLabels[i]));
  }
  return absl::OkStatus();
}

ActionSample AssessActionSample(ActionStage stage,
                                const WallJointInspectResult& trace,
                                bool lower) {
  ActionSample sample;
  sample.stage = stage;
  sample.point = {trace.tile_x, trace.tile_y};
  sample.profile = trace.profile_name;
  sample.kit_source = trace.kit_source_kind;
  sample.palette = trace.palette_id;
  sample.attribute = lower ? trace.lower_name : trace.upper_name;
  sample.collision_source = lower ? trace.lower_source : trace.upper_source;
  sample.overwritten = trace.same_layer_overwritten_count;
  sample.owner = "No resolved writer";
  if (trace.effective_writer) {
    const auto& writer = *trace.effective_writer;
    sample.writer_id = writer.object_id;
    sample.writer_index = writer.object_index;
    sample.owner =
        writer.class_label.empty() ? writer.source_kind : writer.class_label;
    // The pattern editor's generic "2x4 Class" describes the word grid,
    // not the object that owns the player's contact.
    if (writer.object_id >= 0 && writer.role_group == "Other")
      sample.owner = absl::StrFormat("$%03X %s", writer.object_id,
                                     GetObjectName(writer.object_id));
    if (writer.door_index >= 0) {
      sample.door_type = writer.door_type;
      sample.door_direction = writer.door_direction;
      sample.writer_index = writer.door_index;
      sample.owner = writer.door_name;
    }
  }
  bool special = false;
  bool unknown = trace.unmodeled;
  for (const auto& cell : trace.neighbors) {
    if (cell.tile_x < trace.tile_x || cell.tile_y < trace.tile_y ||
        cell.tile_x > trace.tile_x + 1 || cell.tile_y > trace.tile_y + 1)
      continue;
    sample.cells.push_back({cell.tile_x, cell.tile_y, cell.bg1_word,
                            cell.bg2_word, cell.upper_attr, cell.lower_attr,
                            cell.final_object_id, cell.source_sheet_id,
                            cell.has_custom_collision, cell.unmodeled,
                            cell.final_source_kind});
    const int attr = lower ? cell.lower_attr : cell.upper_attr;
    // Only the plain collision attributes in TileTypeNames are unambiguous.
    if (attr >= 1 && attr <= 4)
      ++sample.solid_cells;
    else if (attr != 0)
      special = true;
    unknown |= cell.unmodeled;
  }
  if (sample.cells.size() != 4)
    sample.assessment =
        "Sample crosses the room edge. Check the adjacent room.";
  else if (trace.unmodeled && !trace.unmodeled_reason.empty())
    sample.assessment = trace.unmodeled_reason;
  else if (unknown)
    sample.assessment = "Unmodeled drawing. Inspect the rendered scene.";
  else if (sample.door_type >= 0)
    sample.assessment = "Door contact. Verify opening state and reverse entry.";
  else if (sample.solid_cells > 0)
    sample.assessment = absl::StrFormat(
        "%d of 4 cells carry collision. Check the approach side.",
        sample.solid_cells);
  else if (special)
    sample.assessment = "Special terrain. Verify equipment and room state.";
  else
    sample.assessment = "Standard floor attributes. Movement untested.";
  return sample;
}

absl::StatusOr<DungeonActionReview> InspectDungeonAction(
    WallJointInspectRequest context, const DungeonActionPlan& plan) {
  RETURN_IF_ERROR(ValidateActionPlan(plan));
  context.scan_character_usage = false;
  context.neighborhood_radius = 1;
  context.layer = WallJointLayerFilter::kAuto;
  DungeonActionReview review{context.room_id, plan.lower, {}};
  for (size_t i = 0; i < plan.points.size(); ++i) {
    const auto point = plan.points[i];
    if (Missing(point))
      continue;
    context.tile_x = point.x;
    context.tile_y = point.y;
    ASSIGN_OR_RETURN(auto trace, InspectWallJoint(context));
    review.samples.push_back(
        AssessActionSample(static_cast<ActionStage>(i), trace, plan.lower));
  }
  return review;
}

ActionComparison CompareActionSample(const DungeonActionReview& before,
                                     const DungeonActionReview& after,
                                     ActionStage stage) {
  if (before.room != after.room || before.lower != after.lower)
    return ActionComparison::Unpaired;
  auto match = [stage](const ActionSample& s) {
    return s.stage == stage;
  };
  const auto a =
      std::find_if(before.samples.begin(), before.samples.end(), match);
  const auto b =
      std::find_if(after.samples.begin(), after.samples.end(), match);
  if (a == before.samples.end() || b == after.samples.end() ||
      a->point != b->point || a->cells.size() != 4 || b->cells.size() != 4)
    return ActionComparison::Unpaired;
  if (*a == *b)
    return ActionComparison::Unchanged;
  // Compare the entire sample after ignoring only SNES BG word bits 10..12.
  // A new character, flip, priority, writer or collision is a separate change.
  auto stripped = [](ActionSample sample) {
    for (auto& cell : sample.cells) {
      cell.bg1 &= ~0x1C00;
      cell.bg2 &= ~0x1C00;
    }
    return sample;
  };
  return stripped(*a) == stripped(*b) ? ActionComparison::TilePaletteOnly
                                      : ActionComparison::Changed;
}

const char* ActionComparisonName(ActionComparison value) {
  switch (value) {
    case ActionComparison::Changed:
      return "changed";
    case ActionComparison::TilePaletteOnly:
      return "tile_palette_only";
    case ActionComparison::Unchanged:
      return "unchanged";
    default:
      return "unpaired";
  }
}

}  // namespace yaze::zelda3
