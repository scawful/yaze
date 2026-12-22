#ifndef YAZE_APP_EDITOR_PLANNING_PLAN_WORK_LIST_H_
#define YAZE_APP_EDITOR_PLANNING_PLAN_WORK_LIST_H_

#include <filesystem>
#include <string>
#include <string_view>

#include "core/plan_work_snapshot.h"

namespace yaze::editor {
using core::PlanWorkItem;
using core::PlanWorkSnapshot;

class PlanWorkList {
 public:
  void Refresh(const std::string& plan_path, double now, bool force = false);
  const PlanWorkSnapshot& snapshot() const { return snapshot_; }
  const std::string& error() const { return error_; }
  // Draws the report and returns one explicit editor jump, if clicked.
  std::string Draw(const std::string& plan_path, std::string_view saved);

 private:
  PlanWorkSnapshot snapshot_;
  std::string plan_path_, error_, selected_, filter_;
  std::filesystem::file_time_type mtime_{};
  double refresh_at_ = 0, copied_until_ = 0;
};
}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_PLANNING_PLAN_WORK_LIST_H_
