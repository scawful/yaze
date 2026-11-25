#ifndef YAZE_APP_EDITOR_SYSTEM_PROPOSAL_DRAWER_H
#define YAZE_APP_EDITOR_SYSTEM_PROPOSAL_DRAWER_H

#include <functional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/planning/proposal_registry.h"

namespace yaze {
class Rom;
}

namespace yaze {
namespace editor {

/**
 * @class ProposalDrawer
 * @brief ImGui drawer for displaying and managing agent proposals
 *
 * Provides a UI for reviewing agent-generated ROM modification proposals,
 * including:
 * - List of all proposals with status indicators
 * - Detailed view of selected proposal (metadata, diff, logs)
 * - Accept/Reject controls
 * - Filtering by status (Pending/Accepted/Rejected)
 *
 * Integrates with the CLI ProposalRegistry service to enable
 * human-in-the-loop review of agentic modifications.
 */
class ProposalDrawer {
 public:
  ProposalDrawer();
  ~ProposalDrawer() = default;

  // Cancel pending review actions when the active ROM changes.
  void SetRom(Rom* rom);

  // Also invalidate review state when the current ROM is replaced in place.
  void InvalidateRomContext();

  // Optional route to the project Proposal Inbox view.
  void SetOpenProposalInboxCallback(std::function<void()> callback) {
    open_proposal_inbox_callback_ = std::move(callback);
  }

  // Render the proposal drawer UI (creates own window)
  void Draw();

  // Render just the content (for embedding in another window like RightDrawerManager)
  void DrawContent();

  // Show/hide the drawer
  void Show() { visible_ = true; }
  void Hide() { visible_ = false; }
  void Toggle() { visible_ = !visible_; }
  bool IsVisible() const { return visible_; }
  bool HasActiveProposalsOrPendingAction() const {
    return !proposals_.empty() || show_confirm_dialog_ ||
           !confirm_action_.empty();
  }
  void FocusProposal(const std::string& proposal_id);

 private:
  friend class ProposalDrawerTestPeer;

  void DrawProposalList();
  void DrawProposalDetail();
  void DrawStatusFilter();
  void DrawActionButtons();
  void DrawConfirmationDialog();
  void CancelPendingAction();

  absl::Status AcceptProposal(const std::string& proposal_id);
  absl::Status RejectProposal(const std::string& proposal_id);
  absl::Status DeleteProposal(const std::string& proposal_id);

  void RefreshProposals();
  void SelectProposal(const std::string& proposal_id);

  bool visible_ = false;
  bool needs_refresh_ = true;

  // Filter state
  enum class StatusFilter { kAll, kPending, kAccepted, kRejected };
  StatusFilter status_filter_ = StatusFilter::kAll;

  // Proposal state
  std::vector<cli::ProposalRegistry::ProposalMetadata> proposals_;
  std::string selected_proposal_id_;
  cli::ProposalRegistry::ProposalMetadata* selected_proposal_ = nullptr;

  // Diff display state
  std::string diff_content_;
  std::string log_content_;
  int log_display_lines_ = 50;

  // UI state
  float drawer_width_ = 400.0f;
  bool show_confirm_dialog_ = false;
  std::string confirm_action_;
  std::string confirm_proposal_id_;
  absl::Status action_status_;
  std::string action_feedback_;

  // Current review context. Applying a proposal requires a normal editor edit.
  Rom* rom_ = nullptr;
  std::function<void()> open_proposal_inbox_callback_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SYSTEM_PROPOSAL_DRAWER_H
