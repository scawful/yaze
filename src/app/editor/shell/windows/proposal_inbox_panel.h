#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_INBOX_PANEL_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_INBOX_PANEL_H_

#include <chrono>
#include <filesystem>
#include <functional>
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
  struct Actions {
    std::function<absl::Status(const Entry&)> open;
    std::function<absl::Status(const Entry&)> diff;
    std::function<bool(const Entry&)> can_apply;
    std::function<absl::Status(const Entry&)> apply;
    std::function<std::string()> baseline;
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
  int pending_count() const { return pending_count_; }
  void Draw(bool* open) override;

 private:
  friend struct ProposalInboxPanelTestPeer;
  void Reload();
  void ReloadLedgerIfChanged(bool force = false);
  void DrawShortcuts(const std::vector<const Entry*>& visible);
  void DrawRow(const Entry& row);
  void DrawDetails(const Entry& row);
  bool MatchesFilter(const Entry& row) const;
  void DrawAddRom();
  enum class Action {
    kOpen,
    kCompare,
    kApply,
    kApprove,
    kWithdraw,
    kLater,
    kDismiss,
    kRestore
  };
  struct Request {
    Entry entry;
    Action action;
    std::optional<Entry> from_draft = std::nullopt;
  };
  std::optional<Request> requested_;
  static const Entry* ComparisonForDraft(const Entry& draft,
                                         const std::vector<Entry>& offers);
  std::string baseline_, candidate_, add_error_;
  std::filesystem::path add_owner_;
  void RunAction(const Entry& row, Action action,
                 const Entry* from_draft = nullptr);
  void ChangeState(const Entry& row, State state);

  ProposalPreview preview_;
  Actions actions_;
  std::filesystem::path directory_;
  std::string project_path_;
  struct LedgerVerdict {
    std::string decision;
    std::string comment;
    std::string at;
  };
  std::optional<std::filesystem::file_time_type> stamp_, decision_stamp_,
      ledger_stamp_;
  core::ProposalMergeDecisions decisions_;
  std::unordered_map<std::string, LedgerVerdict> ledger_verdicts_;
  std::string decision_error_;
  std::chrono::steady_clock::time_point next_check_{};
  std::vector<Entry> rows_;
  std::string selected_kind_, selected_id_, search_, load_error_, action_error_;
  int pending_count_ = 0;
  bool history_ = false;
  std::optional<bool> requested_history_;
  bool reveal_selection_ = false;
  bool waiting_for_dock_ = false;
  bool refresh_requested_ = false;
};

}  // namespace yaze::editor
#endif
