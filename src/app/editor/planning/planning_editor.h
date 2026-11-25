#ifndef YAZE_APP_EDITOR_PLANNING_PLANNING_EDITOR_H_
#define YAZE_APP_EDITOR_PLANNING_PLANNING_EDITOR_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/editor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "core/custom_gfx_manifest.h"
#include "core/planning_ops_index.h"
#include "core/project_plan.h"

namespace yaze::editor {

enum class PlanningQueueFilter {
  kOpen = 0,
  kInProgress,
  kReady,
  kHeld,
  kAll,
};

// Pure queue filter helper (unit-tested directly without an ImGui frame).
std::vector<int> FilterPlanningQueueItems(
    const std::vector<core::PlanningQueueItem>& items,
    PlanningQueueFilter filter, std::string_view query = {});

// One route group (for example "Act 1") with its item progress, in the order
// the group first appears in the route. Steps with no group share "".
struct PlanRouteGroupSummary {
  std::string group;
  std::vector<int> step_indices;
  int items_total = 0;
  int items_implemented = 0;
};
std::vector<PlanRouteGroupSummary> SummarizeRouteGroups(
    const core::ProjectPlan& plan);
// Index of the milestone whose start..end dates contain `today` (YYYY-MM-DD),
// or -1. Unlike ProjectPlan::CurrentMilestone this ignores the status field,
// so a milestone left "active" after its end date does not hide the real one.
int MilestoneIndexForDate(const core::ProjectPlan& plan,
                          std::string_view today);
// True when the step's code, title, group, kind or note contains `query`
// (case-insensitive). An empty query matches every step.
bool RouteStepMatches(const core::PlanRouteStep& step, std::string_view query);
// Checks a typed route-step Id before it replaces `current_id`. Rejects an
// empty (or all-whitespace) Id and an Id another step already uses. Leaving
// the Id unchanged is OK.
absl::Status ValidateStepIdEdit(const core::ProjectPlan& plan,
                                std::string_view current_id,
                                std::string_view proposed_id);

// Project planning: goal, milestones, play route and open decisions, kept in
// the yaze.plan/1 file named by the project's [planning] section. Works with
// or without a ROM and never writes the ROM; Save() writes only the plan file.
class PlanningEditor : public Editor {
  friend class PlanningEditorTestPeer;

 public:
  PlanningEditor() { type_ = EditorType::kPlanning; }

  void Initialize() override;
  absl::Status Load() override { return absl::OkStatus(); }
  absl::Status Save() override;
  absl::Status Update() override;

  absl::Status Undo() override { return absl::OkStatus(); }
  absl::Status Redo() override { return absl::OkStatus(); }
  absl::Status Cut() override { return absl::OkStatus(); }
  absl::Status Copy() override { return absl::OkStatus(); }
  absl::Status Paste() override { return absl::OkStatus(); }
  absl::Status Find() override { return absl::OkStatus(); }
  bool CanUndo() const override { return false; }
  bool CanRedo() const override { return false; }
  bool CanCut() const override { return false; }
  bool CanCopy() const override { return false; }
  bool CanPaste() const override { return false; }

  void DrawOverview();
  void DrawRoute();
  void DrawOps();

  // Loads or refreshes the cached planning ops snapshot (locks, queue, review
  // boards, proposals, checkpoints, expectations, and plan health).
  absl::Status RefreshOpsSnapshot();
  const std::optional<core::PlanningOpsSnapshot>& ops_snapshot() const {
    return ops_snapshot_;
  }
  void AskAgentAboutQueueItem(const core::PlanningQueueItem& item);

  bool dirty() const { return dirty_; }
  bool HasPendingProjectDraftChanges() const { return dirty_; }
  // Called only after an authorized project replacement succeeds, or an
  // explicit discard. A failed or canceled open must preserve the draft.
  void DiscardProjectDraftChanges();
  const std::optional<core::ProjectPlan>& plan() const { return plan_; }
  bool show_hover_details() const { return show_hover_details_; }

 private:
  // Loads the plan when the project's [planning] path changes.
  absl::Status SyncWithProject();
  absl::Status Reload(bool discard_changes = false);
  bool DrawPlanHeader();
  void DrawNoPlan();
  void DrawGoal();
  void DrawMilestones();
  void DrawRouteStrip();
  void DrawDecisionQueue();
  void DrawReferences();
  void DrawAgentStatus();
  // Read-only agent observation for "<kind>:<id>", drawn under the user's
  // editable fields for that entry.
  void DrawAgentObservation(const std::string& key);
  void DrawStepList();
  void DrawStepDetail();
  void DrawItems();
  void DrawTargets(const std::vector<std::string>& targets, const char* id);
  void OpenTarget(const std::string& target);
  void EnsureOpsSnapshotFresh();
  void EnsureCustomGfxCatalogFresh();
  void DrawOpsLocksBanner(const core::PlanningOpsSnapshot& snapshot);
  void DrawOpsQueueTable(const core::PlanningOpsSnapshot& snapshot);
  void DrawOpsReviewPulse(const core::PlanningOpsSnapshot& snapshot);
  void DrawOpsPlanHealth(const core::PlanningOpsSnapshot& snapshot);
  void DrawOpsCatalogAndAssets();
  void OpenAgentWindow(const std::string& window_id);
  void MarkDirty() { dirty_ = true; }

  enum class RemovalKind { kNone, kStep, kItem };
  // Remove acts only through RequestRemoval -> confirm dialog ->
  // ConfirmPendingRemoval; the request itself changes no plan data.
  void RequestRemoval(RemovalKind kind, const std::string& id,
                      std::string label);
  bool ConfirmPendingRemoval();
  void CancelPendingRemoval();
  void DrawRemovalConfirm();
  // Commits the Id buffer typed for `step_id`; keeps the old Id and sets
  // step_id_error_ when validation fails.
  void CommitStepIdEdit(std::string step_id);

  std::string plan_path_;
  std::string project_path_;
  std::string loaded_source_;
  std::optional<core::ProjectPlan> plan_;
  std::string load_error_;
  std::string save_error_;
  std::string new_plan_path_;
  bool dirty_ = false;
  bool panels_registered_ = false;
  int selected_step_ = -1;
  int selected_item_ = -1;
  bool items_at_step_only_ = true;
  bool editing_goal_ = false;
  std::string step_search_;
  std::string item_search_;
  float route_top_height_ = 320.0f;
  RemovalKind pending_removal_ = RemovalKind::kNone;
  std::string pending_removal_id_;
  std::string pending_removal_label_;
  // Step Id edit buffer; step_id_edit_for_ is the step it was seeded from.
  std::string step_id_edit_;
  std::string step_id_edit_for_;
  std::string step_id_error_;

  // Cached operational snapshot for `planning.ops`.
  std::optional<core::PlanningOpsSnapshot> ops_snapshot_;
  std::string ops_snapshot_project_path_;
  std::string ops_load_error_;
  bool ops_snapshot_dirty_ = true;
  PlanningQueueFilter ops_queue_filter_ = PlanningQueueFilter::kOpen;
  std::string ops_queue_search_;
  bool show_hover_details_ = false;
  std::optional<core::CustomGfxManifest> custom_gfx_cache_;
  std::string custom_gfx_cache_project_;
  bool custom_gfx_cache_attempted_ = false;
  std::vector<CatalogSheetSource> ops_catalog_sources_;
  bool ops_catalog_loaded_ = false;
  std::string ops_catalog_search_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_PLANNING_PLANNING_EDITOR_H_
