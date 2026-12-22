#ifndef YAZE_CORE_PLAN_WORK_SNAPSHOT_H_
#define YAZE_CORE_PLAN_WORK_SNAPSHOT_H_

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::core {

std::string PlanWorkTargetLabel(std::string_view target);

// Independent of the editable plan. A work report never authorizes a save,
// imports a draft or changes the project's current editor session.
struct PlanWorkItem {
  std::string id, title, owner, state, change, edit, proof, next, check,
      cleanup;
  std::vector<std::string> targets;
  bool Matches(std::string_view search) const;
};

struct PlanWorkSnapshot {
  std::string as_of, saved_sha1;
  std::vector<PlanWorkItem> items;
  static absl::StatusOr<PlanWorkSnapshot> Parse(std::string_view text);
  static std::filesystem::path PathForPlan(const std::string& plan_path);
  static absl::StatusOr<PlanWorkSnapshot> Load(const std::string& plan_path);
  bool MatchesSave(std::string_view saved) const;
  std::string Brief(const PlanWorkItem& item) const;
};

}  // namespace yaze::core

#endif  // YAZE_CORE_PLAN_WORK_SNAPSHOT_H_
