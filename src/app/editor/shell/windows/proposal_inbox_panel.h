#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_INBOX_PANEL_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_INBOX_PANEL_H_

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/editor/shell/windows/proposal_preview.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/proposal_merge_decision.h"
#include "core/proposal_queue.h"

namespace yaze::editor {

class ProposalInboxPanel : public WindowContent {
 public:
  using Entry = core::ProposalQueueEntry;
  using State = core::ProposalQueueState;
  struct CellReview {
    bool blocked = false;
    std::string message;
  };
  struct Actions {
    std::function<absl::Status(const Entry&)> open;
    std::function<absl::Status(const Entry&)> diff;
    std::function<bool(const Entry&)> can_apply;
    std::function<absl::Status(const Entry&)> apply;
    std::function<std::string()> baseline;
    std::function<std::string()> active_rom_sha256;
    // Reaches the planning board (GET/POST). Null keeps the inbox on the local
    // queue; kUnavailable from it means the board is offline.
    core::ReviewHttpTransport board_http;
    // Opens a URL in the browser (the board's decision form). Null uses the
    // platform default; tests inject a recorder.
    std::function<bool(const std::string&)> open_url;
    std::function<CellReview(const Entry&)> review_cells;
    std::function<bool()> draw_ipad;
  };

  explicit ProposalInboxPanel(Actions actions) : actions_(std::move(actions)) {}
  std::string GetId() const override { return "proposal.inbox"; }
  std::string GetDisplayName() const override { return "Proposals"; }
  std::string GetIcon() const override { return ICON_MD_INBOX; }
  std::string GetEditorCategory() const override { return "Project"; }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }

  float GetPreferredWidth() const override { return 960.0f; }
  float GetPreferredHeight() const override { return 620.0f; }
  void OnClose() override {
    preview_.Clear();
    waiting_for_dock_ = false;
  }
  void SetWaitingForDock(bool waiting) { waiting_for_dock_ = waiting; }
  bool waiting_for_dock() const { return waiting_for_dock_; }

  void Poll(const project::YazeProject* project, bool force = false);
  absl::Status SelectRevision(const Entry& entry);
  // The one waiting count: the board's waiting items plus queue rows it does
  // not know. Without a reachable board it is the local queue alone.
  int pending_count() const { return pending_count_; }
  bool board_connected() const { return board_.has_value(); }
  void Draw(bool* open) override;
  // Compact triage UI for the right sidebar drawer. Invokes
  // on_open_full_inbox when the user wants the full Proposal Inbox window.
  void DrawCompactDrawer(const std::function<void()>& on_open_full_inbox);

 private:
  friend struct ProposalInboxPanelTestPeer;
  using ReviewRow = core::ReviewRow;
  using Group = core::ReviewGroup;
  void Reload();
  void Rebuild();
  void RefreshHealth();
  bool PollBoardResult();
  void StartBoardFetch(bool force);
  core::ProposalQueueEntryHealth HealthFor(const ReviewRow& row) const;
  void DrawRow(const ReviewRow& row);
  void DrawDetails(const ReviewRow& row, bool compact = false);
  void DrawChanges(const ReviewRow& row);
  void DrawBoardStatus();
  bool MatchesFilter(const ReviewRow& row) const;
  bool RowIsSelected(const ReviewRow& row) const;
  void SelectRow(const ReviewRow& row);
  void DrawAddRom();
  enum class Action {
    kOpen,
    kCompare,
    kApply,
    kApprove,
    kWithdraw,
    kLater,
    kDismiss,
    kRestore,
    kSendBack,
    kChooseOnBoard
  };
  struct Request {
    Entry entry;
    Action action;
    std::optional<Entry> from_draft = std::nullopt;
    // Set for decisions that go straight to the board's verdict API.
    std::string board_item_id = {};
    std::string note = {};
    // What the reviewer saw; guards a board Accept against a moved item.
    core::BoardDecisionPrecondition precondition = {};
  };
  std::optional<Request> requested_;
  static const Entry* ComparisonForDraft(const Entry& draft,
                                         const std::vector<Entry>& offers);
  std::string baseline_, candidate_, add_error_;
  std::filesystem::path add_owner_;
  void RunAction(const Entry& row, Action action,
                 const Entry* from_draft = nullptr);
  void ChangeState(const Entry& row, State state);
  void RunBoardAction(const Request& request);
  absl::Status DecideOnBoard(
      const std::string& item_id, core::BoardDecision decision,
      const std::string& note,
      const core::BoardDecisionPrecondition& precondition = {});
  absl::Status OpenBoardDecisionForm(const std::string& item_id);
  const ReviewRow* ReviewRowForLocal(const Entry& entry) const;

  ProposalPreview preview_;
  Actions actions_;
  std::filesystem::path directory_;
  std::string project_path_;
  std::optional<std::filesystem::file_time_type> stamp_, decision_stamp_;
  core::ProposalMergeDecisions decisions_;
  std::string decision_error_;
  std::chrono::steady_clock::time_point next_check_{};
  std::vector<Entry> rows_;
  core::ReviewList review_;
  std::vector<core::ProposalQueueEntryHealth> row_health_;
  std::optional<core::BoardReviewList> board_;
  std::future<absl::StatusOr<core::BoardReviewList>> board_fetch_;
  std::chrono::steady_clock::time_point next_board_fetch_{};
  std::string board_error_;
  bool board_offline_ = false;
  bool board_refresh_requested_ = false;
  std::string note_, note_owner_, note_sent_owner_;
  std::unordered_map<std::string, std::string> note_drafts_;
  int narrow_tab_ = 1;  // 0 = Queue, 1 = Review
  bool group_open_[5] = {true, false, false, false, false};
  std::string active_rom_sha256_;
  std::string selected_kind_, selected_id_, search_, load_error_, action_error_;
  int pending_count_ = 0;
  bool history_ = false;
  bool reveal_selection_ = false;
  bool waiting_for_dock_ = false;
  bool refresh_requested_ = false;
  bool compact_waiting_only_ = true;
};

}  // namespace yaze::editor
#endif
