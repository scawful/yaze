#include "app/editor/agent/agent_ui_controller.h"

#include <memory>
#include <utility>

#include "absl/strings/ascii.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#include "app/editor/events/core_events.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/icons.h"

#ifdef YAZE_HAS_AGENT_DESK_UI
#include "app/editor/agent/ui/window/agent_desk_panel.h"
#include "app/editor/agent/ui/window/agent_runner_panel.h"
#endif

namespace yaze::editor {

const char* AgentAutonomyModeLabel(AgentAutonomyMode mode) {
  switch (mode) {
    case AgentAutonomyMode::kSuggestOnly:
      return "Suggest Only";
    case AgentAutonomyMode::kStageProposal:
      return "Stage Proposal";
    case AgentAutonomyMode::kAutoVerify:
      return "Auto-Verify";
  }
  return "Suggest Only";
}

const char* AgentAutonomyModeKey(AgentAutonomyMode mode) {
  switch (mode) {
    case AgentAutonomyMode::kSuggestOnly:
      return "suggest_only";
    case AgentAutonomyMode::kStageProposal:
      return "stage_proposal";
    case AgentAutonomyMode::kAutoVerify:
      return "auto_verify";
  }
  return "suggest_only";
}

const char* AgentAutonomyModeIcon(AgentAutonomyMode mode) {
  switch (mode) {
    case AgentAutonomyMode::kSuggestOnly:
      return ICON_MD_LIGHTBULB_OUTLINE;
    case AgentAutonomyMode::kStageProposal:
      return ICON_MD_EDIT_NOTE;
    case AgentAutonomyMode::kAutoVerify:
      return ICON_MD_VERIFIED_USER;
  }
  return ICON_MD_LIGHTBULB_OUTLINE;
}

const char* AgentAutonomyModeDescription(AgentAutonomyMode mode) {
  switch (mode) {
    case AgentAutonomyMode::kSuggestOnly:
      return "Read-only analysis and advice. Never stages proposals or edits "
             "files.";
    case AgentAutonomyMode::kStageProposal:
      return "Prepares reviewable proposals and review boards for explicit "
             "approval before any write.";
    case AgentAutonomyMode::kAutoVerify:
      return "Runs read-only verification checks and attaches pass/fail "
             "evidence to staged proposals.";
  }
  return "Read-only analysis and advice.";
}

const char* AgentAutonomyModePromptDirective(AgentAutonomyMode mode) {
  switch (mode) {
    case AgentAutonomyMode::kSuggestOnly:
      return "Autonomy policy: SUGGEST_ONLY. Provide read-only analysis and "
             "suggested commands only; do not propose direct ROM/file writes.";
    case AgentAutonomyMode::kStageProposal:
      return "Autonomy policy: STAGE_PROPOSAL. Stage changes as inspectable "
             "proposals or review boards requiring explicit human approval.";
    case AgentAutonomyMode::kAutoVerify:
      return "Autonomy policy: AUTO_VERIFY. Run read-only verification checks "
             "and report concrete pass/fail evidence and diff summaries with "
             "any staged proposal.";
  }
  return "Autonomy policy: SUGGEST_ONLY.";
}

std::optional<AgentAutonomyMode> ParseAgentAutonomyMode(
    std::string_view token) {
  const std::string normalized =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(token));
  if (normalized == "suggest_only" || normalized == "suggest" ||
      normalized == "suggest only") {
    return AgentAutonomyMode::kSuggestOnly;
  }
  if (normalized == "stage_proposal" || normalized == "stage" ||
      normalized == "stage proposal") {
    return AgentAutonomyMode::kStageProposal;
  }
  if (normalized == "auto_verify" || normalized == "auto-verify" ||
      normalized == "auto verify") {
    return AgentAutonomyMode::kAutoVerify;
  }
  return std::nullopt;
}

AgentUiController::AgentUiController() = default;

AgentUiController::~AgentUiController() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (runner_view_) {
    runner_view_->Shutdown();
  }
  runner_view_.reset();
  desk_view_.reset();
#endif
}

void AgentUiController::Initialize(ToastManager* toast_manager,
                                   ProposalDrawer* proposal_drawer,
                                   RightDrawerManager* right_drawer_manager,
                                   WorkspaceWindowManager* window_manager,
                                   UserSettings* user_settings) {
  toast_manager_ = toast_manager;
  proposal_drawer_ = proposal_drawer;
  right_drawer_manager_ = right_drawer_manager;
  window_manager_ = window_manager;
  user_settings_ = user_settings;

  if (right_drawer_manager_) {
    right_drawer_manager_->SetAgentUiController(this);
  }

#ifdef YAZE_HAS_AGENT_DESK_UI
  if (initialized_) {
    return;
  }
  initialized_ = true;

  desk_view_ = std::make_shared<AgentDeskView>();
  runner_view_ = std::make_shared<AgentRunnerView>();

  desk_view_->SetToastManager(toast_manager_);
  runner_view_->SetToastManager(toast_manager_);

  if (project_) {
    desk_view_->SetProjectContext(project_);
    runner_view_->SetProjectContext(project_);
  }
  if (rom_) {
    desk_view_->SetRomContext(rom_);
    runner_view_->SetRomContext(rom_);
  }

  std::weak_ptr<AgentRunnerView> weak_runner = runner_view_;
  std::weak_ptr<AgentDeskView> weak_desk = desk_view_;

  AgentDeskCallbacks desk_callbacks;
  desk_callbacks.on_open_review_board = [this](const std::string& board_id,
                                               const std::string& boards_dir) {
    OpenReviewBoard(board_id, boards_dir);
  };
  desk_callbacks.on_open_live_proposals =
      [this](int map_id, const std::string& packet_path) {
        OpenLiveProposals(map_id, packet_path);
      };
  desk_callbacks.on_open_character = open_character_;
  desk_callbacks.on_open_full_desk = [this]() {
    OpenFullDesk();
  };
  desk_callbacks.on_seed_runner = [this](const std::string& title,
                                         const std::string& context,
                                         const std::string& prompt) {
    SeedRunnerPrompt(title, context, prompt, /*open_drawer=*/true);
  };
  desk_callbacks.get_available_backend_count = [weak_runner]() -> int {
    if (auto runner = weak_runner.lock()) {
      return runner->AvailableBackendCount();
    }
    return 0;
  };
  desk_view_->SetCallbacks(std::move(desk_callbacks));

  runner_view_->SetPlanSummaryProvider([weak_desk]() -> std::string {
    if (auto desk = weak_desk.lock()) {
      return desk->BuildActivePlanSummary();
    }
    return {};
  });
  runner_view_->SetOpenDeskCallback([this]() { OpenFullDesk(); });
  if (live_editor_context_provider_) {
    runner_view_->SetLiveEditorContextProvider(live_editor_context_provider_);
  }
  if (review_action_callback_) {
    runner_view_->SetNativeActionCallback(review_action_callback_);
  }
  runner_view_->SetBackendSelectionChangedCallback(
      [this](const std::string& provider, const std::string& model) {
        if (!user_settings_) {
          return;
        }
        auto& prefs = user_settings_->prefs();
        bool changed = false;
        if (!provider.empty() && prefs.ai_provider_name != provider) {
          prefs.ai_provider_name = provider;
          changed = true;
        }
        if (prefs.ai_model != model) {
          prefs.ai_model = model;
          changed = true;
        }
        if (changed && !applying_user_settings_ && on_settings_dirty_) {
          on_settings_dirty_();
        }
      });
  runner_view_->SetCommandOutputCallback(
      [this](const std::string& command, const std::string& output, bool ok) {
        if (right_drawer_manager_) {
          right_drawer_manager_->SetToolOutput(
              ok ? "z3ed Inspection Output" : "z3ed Command Error", command,
              output);
          right_drawer_manager_->OpenDrawer(
              RightDrawerManager::DrawerType::kToolOutput);
        } else if (toast_manager_) {
          toast_manager_->Show(
              ok ? ("Ran: " + command) : ("Command failed: " + command),
              ok ? ToastType::kSuccess : ToastType::kError);
        }
      });
  runner_view_->SetAutonomyMode(autonomy_mode_);
  desk_view_->SetAutonomyMode(autonomy_mode_);
  runner_view_->SetAutonomyModeChangedCallback(
      [this](AgentAutonomyMode mode) { SetAutonomyMode(mode); });

  if (window_manager_) {
    window_manager_->RegisterWindowContent(
        std::make_unique<AgentDeskPanel>(desk_view_));
    window_manager_->RegisterWindowContent(
        std::make_unique<AgentRunnerPanel>(runner_view_));
  }
#else
  initialized_ = true;
#endif
}

void AgentUiController::ApplyUserSettingsDefaults(bool force) {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (!user_settings_ || !runner_view_) {
    return;
  }
  if (settings_applied_ && !force) {
    return;
  }
  settings_applied_ = true;
  const std::string saved_provider = user_settings_->prefs().ai_provider_name;
  const std::string saved_model = user_settings_->prefs().ai_model;
  applying_user_settings_ = true;
  if (!saved_provider.empty()) {
    runner_view_->SelectProvider(saved_provider);
  }
  if (!saved_model.empty()) {
    runner_view_->SetSelectedModel(saved_model);
  }
  applying_user_settings_ = false;
#else
  (void)force;
#endif
}

void AgentUiController::SetRomContext(Rom* rom) {
  rom_ = rom;
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (desk_view_) {
    desk_view_->SetRomContext(rom);
  }
  if (runner_view_) {
    runner_view_->SetRomContext(rom);
  }
#endif
}

void AgentUiController::SetProjectContext(project::YazeProject* project) {
  const std::string filepath = project ? project->filepath : "";
  const std::string app_data =
      project ? project->workspace_folders.app_data_folder : "";
  const std::string boards = project ? project->planning.review_boards_dir : "";
  const std::string proposals = project ? project->planning.proposals_dir : "";
  const std::string proposal_folder =
      project ? project->workspace_folders.proposal_folder : "";
  const size_t sid =
      window_manager_ ? window_manager_->GetActiveSessionId() : 0;

  const bool project_changed =
      !has_cached_project_ || project_ != project ||
      cached_filepath_ != filepath || cached_app_data_dir_ != app_data ||
      cached_boards_dir_ != boards || cached_proposals_dir_ != proposals ||
      cached_proposal_folder_ != proposal_folder;

  if (!project_changed &&
      (review_view_synced_ && review_view_synced_sid_ == sid)) {
    return;
  }

  project_ = project;
  has_cached_project_ = true;
  cached_filepath_ = filepath;
  cached_app_data_dir_ = app_data;
  cached_boards_dir_ = boards;
  cached_proposals_dir_ = proposals;
  cached_proposal_folder_ = proposal_folder;

#ifdef YAZE_HAS_AGENT_DESK_UI
  if (project_changed) {
    if (desk_view_) {
      desk_view_->SetProjectContext(project);
    }
    if (runner_view_) {
      runner_view_->SetProjectContext(project);
    }
  }
#endif
  SyncReviewBoardsViewContext(/*force_rescan_showcase=*/false);
}

void AgentUiController::SetAsarWrapperContext(
    core::AsarWrapper* /*asar_wrapper*/) {}

void AgentUiController::SetAssemblySymbolTableContext(
    const std::map<std::string, core::AsarSymbol>* /*symbols*/) {}

absl::Status AgentUiController::Update() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (runner_view_) {
    runner_view_->PollAsyncResults();
  }
#endif
  return absl::OkStatus();
}

void AgentUiController::ShowAgent() {
  OpenFullDesk();
}

void AgentUiController::ShowChatHistory() {
  if (right_drawer_manager_) {
    right_drawer_manager_->OpenDrawer(
        RightDrawerManager::DrawerType::kAgentChat);
    return;
  }
  OpenFullDesk();
}

bool AgentUiController::IsAvailable() const {
#ifdef YAZE_HAS_AGENT_DESK_UI
  return desk_view_ != nullptr && runner_view_ != nullptr;
#else
  return false;
#endif
}

void AgentUiController::DrawPopups() {}

AgentEditor* AgentUiController::GetAgentEditor() {
  return nullptr;
}

AgentUIContext* AgentUiController::GetContext() {
  return nullptr;
}

const AgentUIContext* AgentUiController::GetContext() const {
  return nullptr;
}

bool AgentUiController::DrawEmbeddedRunner() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (!runner_view_) {
    return false;
  }
  runner_view_->DrawCompact();
  return true;
#else
  return false;
#endif
}

bool AgentUiController::DrawEmbeddedInbox() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (!desk_view_) {
    return false;
  }
  desk_view_->DrawCompactInbox();
  return true;
#else
  return false;
#endif
}

void AgentUiController::SeedRunnerPrompt(const std::string& title,
                                         const std::string& context,
                                         const std::string& prompt,
                                         bool open_drawer) {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (!runner_view_) {
    return;
  }
  runner_view_->SeedPrompt(title, context, prompt);
  if (open_drawer) {
    if (right_drawer_manager_) {
      right_drawer_manager_->OpenDrawer(
          RightDrawerManager::DrawerType::kAgentChat);
    } else if (window_manager_) {
      window_manager_->OpenWindow("agent.runner");
    }
  }
#else
  (void)title;
  (void)context;
  (void)prompt;
  (void)open_drawer;
#endif
}

void AgentUiController::RefreshInbox() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (desk_view_) {
    desk_view_->RefreshNow();
  }
#endif
}

void AgentUiController::SetReviewActionCallback(ReviewActionCallback callback) {
  review_action_callback_ = std::move(callback);
  review_view_synced_ = false;
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (runner_view_) {
    runner_view_->SetNativeActionCallback(review_action_callback_);
  }
#endif
  SyncReviewBoardsViewContext(/*force_rescan_showcase=*/false);
}

void AgentUiController::SetLiveEditorContextProvider(
    LiveEditorContextProvider provider) {
  live_editor_context_provider_ = std::move(provider);
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (runner_view_) {
    runner_view_->SetLiveEditorContextProvider(live_editor_context_provider_);
  }
#endif
}

bool AgentUiController::IsRunnerBusy() const {
#ifdef YAZE_HAS_AGENT_DESK_UI
  return runner_view_ != nullptr && runner_view_->is_running();
#else
  return false;
#endif
}

void AgentUiController::SyncReviewBoardsViewContext(
    bool force_rescan_showcase) {
  if (!window_manager_) {
    return;
  }
  const size_t sid = window_manager_->GetActiveSessionId();
  auto* view = dynamic_cast<ReviewBoardsView*>(
      window_manager_->GetWindowContent(sid, "agent.review_boards"));
  if (!view) {
    review_view_synced_ = false;
    return;
  }
  view->SetProjectContext(project_);
  if (review_action_callback_) {
    view->SetActionHandler(review_action_callback_);
  }
  if (force_rescan_showcase) {
    view->OpenShowcase("", /*force_rescan=*/true);
  }
  review_view_synced_ = true;
  review_view_synced_sid_ = sid;
}

void AgentUiController::OpenReviewBoard(const std::string& board_id,
                                        const std::string& boards_dir) {
  if (!window_manager_) {
    return;
  }
  const size_t sid = window_manager_->GetActiveSessionId();
  if (window_manager_->GetWindowContent(sid, "agent.review_boards") ==
      nullptr) {
    window_manager_->RegisterRegistryWindowContentsForSession(sid);
  }
  window_manager_->OpenWindow(sid, "agent.review_boards");
  auto* view = dynamic_cast<ReviewBoardsView*>(
      window_manager_->GetWindowContent(sid, "agent.review_boards"));
  if (view) {
    view->SetProjectContext(project_);
    if (review_action_callback_) {
      view->SetActionHandler(review_action_callback_);
    }
    review_view_synced_ = true;
    review_view_synced_sid_ = sid;
    if (!boards_dir.empty()) {
      view->SetBoardsDirectory(boards_dir);
    }
    if (!board_id.empty()) {
      view->SetActiveTab(ReviewBoardsView::ViewTab::kBoards);
      view->SelectBoardById(board_id);
    }
  }
}

void AgentUiController::OpenReviewShowcase(const std::string& card_id,
                                           bool force_rescan) {
  if (!window_manager_) {
    return;
  }
  const size_t sid = window_manager_->GetActiveSessionId();
  if (window_manager_->GetWindowContent(sid, "agent.review_boards") ==
      nullptr) {
    window_manager_->RegisterRegistryWindowContentsForSession(sid);
  }
  window_manager_->OpenWindow(sid, "agent.review_boards");
  auto* view = dynamic_cast<ReviewBoardsView*>(
      window_manager_->GetWindowContent(sid, "agent.review_boards"));
  if (view) {
    view->SetProjectContext(project_);
    if (review_action_callback_) {
      view->SetActionHandler(review_action_callback_);
    }
    review_view_synced_ = true;
    review_view_synced_sid_ = sid;
    view->OpenShowcase(card_id, force_rescan);
  }
}

void AgentUiController::OpenLiveProposals(int map_id,
                                          const std::string& packet_path) {
  if (!packet_path.empty() && review_action_callback_) {
    AgentReviewActionChip chip;
    chip.command = "proposal.load";
    chip.proposal_path = packet_path;
    if (map_id >= 0) {
      chip.map_id = map_id;
    }
    const absl::Status status = review_action_callback_(chip);
    if (!status.ok()) {
      if (toast_manager_) {
        toast_manager_->Show(std::string(status.message()), ToastType::kError);
      }
      return;
    }
  } else if (window_manager_) {
    const size_t sid = window_manager_->GetActiveSessionId();
    window_manager_->OpenWindow(sid, "overworld.proposals");
  }
  if (map_id >= 0) {
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      const size_t sid =
          window_manager_ ? window_manager_->GetActiveSessionId() : 0;
      bus->Publish(JumpToMapRequestEvent::Create(map_id, sid));
    }
  }
}

void AgentUiController::OpenFullDesk() {
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (!window_manager_) {
    return;
  }
  window_manager_->SetActiveCategory("Agent");
  window_manager_->OpenWindow("agent.desk");
  window_manager_->OpenWindow("agent.runner");
#endif
}

void AgentUiController::SetAutonomyMode(AgentAutonomyMode mode) {
  autonomy_mode_ = mode;
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (runner_view_ && runner_view_->autonomy_mode() != mode) {
    runner_view_->SetAutonomyMode(mode);
  }
  if (desk_view_ && desk_view_->autonomy_mode() != mode) {
    desk_view_->SetAutonomyMode(mode);
  }
#endif
}

}  // namespace yaze::editor
