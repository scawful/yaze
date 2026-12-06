#ifndef YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_DESK_PANEL_H_
#define YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_DESK_PANEL_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/planning_ops_index.h"
#include "core/project_plan_agent.h"

namespace yaze {

class Rom;

namespace project {
struct YazeProject;
}

namespace editor {

class ToastManager;

enum class AgentInboxFilter {
  kWaitingOnYou = 0,
  kReviewBoards,
  kLiveProposals,
  kLandingRequests,
  kPlanUpdates,
  kAll,
};

struct AgentInboxCounts {
  int waiting = 0;
  int review_boards = 0;
  int live_proposals = 0;
  int landing_requests = 0;
  int plan_updates = 0;
  int total = 0;
};

enum class LandingHashCheck {
  kMatch,
  kMismatch,
  kNoRomLoaded,
  kMissingBaseHash,
};

// Pure helpers (unit-tested directly without requiring an ImGui frame).
AgentInboxCounts CountAgentInboxEntries(
    const std::vector<core::UnifiedProposalEntry>& entries);

std::vector<int> FilterAgentInboxEntries(
    const std::vector<core::UnifiedProposalEntry>& entries,
    AgentInboxFilter filter, std::string_view query = {});

LandingHashCheck CompareLandingBaseHash(std::string_view expected_base_sha256,
                                        std::string_view current_rom_sha256);

// Evaluates structured trust-calibration cues (verified/unverified/warning +
// provenance + diff summary) for any unified inbox proposal entry.
TrustCalibrationCue EvaluateProposalTrust(
    const core::UnifiedProposalEntry& entry,
    const core::ReviewBoardSummary* board = nullptr,
    std::optional<LandingHashCheck> hash_check = std::nullopt,
    std::optional<bool> plan_cas_match = std::nullopt,
    size_t diff_change_count = 0);

// Parses a `yaze.plan.agent_update/1` packet file and applies it to `plan_path`
// through the CAS-protected publisher (never touching human notes or answers).
absl::StatusOr<core::PlanAgentFileResult> ApplyPlanAgentUpdatePacket(
    const std::string& plan_path, const std::string& packet_path,
    bool dry_run = false);

struct AgentDeskCallbacks {
  std::function<void(const std::string& board_id,
                     const std::string& boards_dir)>
      on_open_review_board;
  std::function<void(int map_id, const std::string& packet_path)>
      on_open_live_proposals;
  std::function<absl::Status(const std::string&)> on_open_character;
  std::function<void()> on_open_full_desk;
  std::function<void(const std::string& title, const std::string& context,
                     const std::string& prompt)>
      on_seed_runner;
  std::function<int()> get_available_backend_count;
};

// Stateful Agent & Review Desk view shared by the full workspace window
// (`agent.desk`) and the right drawer's streamlined Proposals inbox.
class AgentDeskView {
 public:
  AgentDeskView() = default;

  void SetCallbacks(AgentDeskCallbacks callbacks) {
    callbacks_ = std::move(callbacks);
  }
  void SetProjectContext(project::YazeProject* project);
  void SetRomContext(Rom* rom);
  void SetToastManager(ToastManager* toast) { toast_manager_ = toast; }
  void SetAutonomyMode(AgentAutonomyMode mode) { autonomy_mode_ = mode; }
  AgentAutonomyMode autonomy_mode() const { return autonomy_mode_; }

  // Forces an immediate reload of the cached planning ops snapshot & proposals.
  void RefreshNow();

  // Draws the full two-pane Agent & Review Desk workspace panel.
  void Draw();

  // Draws a compact single-column unified inbox for the Right Drawer.
  void DrawCompactInbox();

  // Compact active-plan summary suitable for Agent Runner context chips.
  std::string BuildActivePlanSummary() const;

  // Test & inspection helpers.
  void SetFilter(AgentInboxFilter filter) { filter_ = filter; }
  AgentInboxFilter filter() const { return filter_; }
  void SetSearchQuery(std::string query);
  const std::string& search_query() const { return search_query_; }
  const core::PlanningOpsSnapshot& snapshot() const { return snapshot_; }
  const std::string& selected_id() const { return selected_id_; }
  void SelectProposalId(const std::string& id);
  void LoadSnapshotForTest(core::PlanningOpsSnapshot snapshot);

 private:
  void EnsureFreshSnapshot();
  uint64_t ComputeDirectorySignature() const;
  void InvalidateDetailCaches();
  void EnsureLandingRequestLoaded(const core::UnifiedProposalEntry& entry);
  void EnsurePlanUpdateLoaded(const core::UnifiedProposalEntry& entry);
  std::string CurrentRomSha256();
  const core::ReviewBoardSummary* FindReviewBoardSummary(
      const std::string& id) const;

  void DrawFilterBar(bool compact);
  void DrawInboxList(const std::vector<int>& visible_indices, float height);
  void DrawEntryDetail(const core::UnifiedProposalEntry& entry, bool compact);
  void DrawReviewBoardDetail(const core::UnifiedProposalEntry& entry,
                             bool compact);
  void DrawLiveProposalDetail(const core::UnifiedProposalEntry& entry,
                              bool compact);
  void DrawLandingRequestDetail(const core::UnifiedProposalEntry& entry,
                                bool compact);
  void DrawPlanUpdateDetail(const core::UnifiedProposalEntry& entry,
                            bool compact);
  void DrawOpsStatusStrip(bool compact);

  project::YazeProject* project_ = nullptr;
  Rom* rom_ = nullptr;
  ToastManager* toast_manager_ = nullptr;
  AgentDeskCallbacks callbacks_;
  AgentAutonomyMode autonomy_mode_ = AgentAutonomyMode::kSuggestOnly;

  std::string cached_project_path_;
  const AgentInboxCounts& CachedInboxCounts();
  const std::vector<int>& CachedFilteredEntries();

  std::string cached_boards_dir_;
  std::string cached_proposals_dir_;
  bool has_cached_project_context_ = false;
  std::string cached_raw_boards_dir_;
  std::string cached_raw_proposals_dir_;
  std::string cached_raw_proposal_folder_;
  core::PlanningOpsSnapshot snapshot_;
  size_t snapshot_revision_ = 1;
  size_t cached_inbox_counts_revision_ = 0;
  AgentInboxCounts cached_inbox_counts_;
  size_t cached_filtered_revision_ = 0;
  AgentInboxFilter cached_filter_mode_ = AgentInboxFilter::kAll;
  std::string cached_filter_query_;
  std::vector<int> cached_filtered_entries_;
  bool loaded_once_ = false;
  bool needs_refresh_ = true;
  uint64_t last_dir_signature_ = 0;
  std::chrono::steady_clock::time_point last_poll_at_{};

  AgentInboxFilter filter_ = AgentInboxFilter::kWaitingOnYou;
  std::string search_query_;
  std::string selected_id_;
  std::string selected_packet_path_;

  // Cached detail inspection for the currently selected LandingRequest.
  std::string landing_cache_path_;
  std::optional<core::LandingRequest> cached_landing_;
  std::string landing_error_;

  // Cached detail inspection for the currently selected PlanAgentUpdate.
  std::string plan_update_cache_path_;
  std::string plan_update_cache_plan_sha_;
  std::optional<core::PlanAgentUpdate> cached_plan_update_;
  std::optional<core::PlanAgentDiff> cached_plan_diff_;
  std::string plan_update_error_;
  std::string plan_apply_status_;
  bool plan_apply_is_error_ = false;

  // Lazily computed SHA-256 of the loaded ROM (recomputed only on change).
  Rom* hashed_rom_ptr_ = nullptr;
  std::string hashed_rom_filename_;
  size_t hashed_rom_size_ = 0;
  bool hashed_rom_dirty_ = false;
  std::string cached_rom_sha256_;
};

// Workspace window wrapper for AgentDeskView (`agent.desk`).
class AgentDeskPanel : public WindowContent {
 public:
  explicit AgentDeskPanel(std::weak_ptr<AgentDeskView> view)
      : view_(std::move(view)) {}

  std::string GetId() const override { return "agent.desk"; }
  std::string GetDisplayName() const override { return "Agent & Review Desk"; }
  std::string GetIcon() const override { return ICON_MD_INBOX; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 10; }
  float GetPreferredWidth() const override { return 760.0f; }
  float GetPreferredHeight() const override { return 560.0f; }
  void Draw(bool* /*p_open*/) override {
    if (auto view = view_.lock()) {
      view->Draw();
    }
  }

 private:
  std::weak_ptr<AgentDeskView> view_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_DESK_PANEL_H_
