#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ACTION_REVIEW_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ACTION_REVIEW_H_

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_wall_joint_inspector.h"

namespace yaze::zelda3 {

// These are planned checkpoints, not a simulated or recorded path. Coordinates
// name the top left of a 2x2 Tile8 sample including the reported contact cell.
enum class ActionStage {
  Approach,
  Cue,
  Contact,
  WrongTry,
  Recovery,
  Return,
  Protect
};
inline constexpr std::array<const char*, 7> kActionKeys = {
    "approach", "cue", "contact", "wrong-try", "recovery", "return", "protect"};
inline constexpr std::array<const char*, 7> kActionLabels = {
    "Approach", "First cue", "Contact",       "Wrong try",
    "Recovery", "Return",    "Protected area"};

struct ActionPoint {
  int x = -1;
  int y = -1;
  bool operator==(const ActionPoint&) const = default;
};

struct DungeonActionPlan {
  std::array<ActionPoint, kActionKeys.size()> points{};
  bool lower = false;
};

struct ActionCell {
  int x, y;
  int bg1, bg2;
  int upper, lower;
  int object_id;
  int source_sheet;
  bool custom;
  bool unmodeled;
  std::string source;
  bool operator==(const ActionCell&) const = default;
};

struct ActionSample {
  ActionStage stage;
  ActionPoint point;
  std::string owner;
  std::string attribute;
  std::string collision_source;
  std::string assessment;
  std::string profile;
  std::string kit_source;
  int palette = 0;
  int door_type = -1;
  int door_direction = -1;
  int writer_index = -1;
  int writer_id = -1;
  int overwritten = 0;
  int solid_cells = 0;
  std::vector<ActionCell> cells;
  bool operator==(const ActionSample&) const = default;
};

struct DungeonActionReview {
  int room;
  bool lower;
  std::vector<ActionSample> samples;
};

// Compare only measured cells. A match does not establish pixel equality,
// dynamic door state, or that the player can travel between samples.
enum class ActionComparison { Unpaired, Unchanged, Changed, TilePaletteOnly };
ActionComparison CompareActionSample(const DungeonActionReview& before,
                                     const DungeonActionReview& after,
                                     ActionStage stage);
const char* ActionComparisonName(ActionComparison value);
absl::Status ValidateActionPlan(const DungeonActionPlan& plan);
ActionSample AssessActionSample(ActionStage stage,
                                const WallJointInspectResult& trace,
                                bool lower);
absl::StatusOr<DungeonActionReview> InspectDungeonAction(
    WallJointInspectRequest context, const DungeonActionPlan& plan);

}  // namespace yaze::zelda3
#endif
