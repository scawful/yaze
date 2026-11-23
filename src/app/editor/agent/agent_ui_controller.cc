#include "app/editor/agent/agent_ui_controller.h"

#include <memory>
#include <utility>

#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#include "app/editor/events/core_events.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"

#ifdef YAZE_HAS_AGENT_DESK_UI
#include "app/editor/agent/ui/window/agent_desk_panel.h"
#include "app/editor/agent/ui/window/agent_runner_panel.h"
#endif

namespace yaze::editor {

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
  desk_callbacks.on_open_live_proposals = [this](int map_id) {
    OpenLiveProposals(map_id);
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

void AgentUiController::ApplyUserSettingsDefaults(bool /*force*/) {}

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
  project_ = project;
#ifdef YAZE_HAS_AGENT_DESK_UI
  if (desk_view_) {
    desk_view_->SetProjectContext(project);
  }
  if (runner_view_) {
    runner_view_->SetProjectContext(project);
  }
#endif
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
    if (!boards_dir.empty()) {
      view->SetBoardsDirectory(boards_dir);
    }
    if (!board_id.empty()) {
      view->SelectBoardById(board_id);
    }
  }
}

void AgentUiController::OpenLiveProposals(int map_id) {
  if (window_manager_) {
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

}  // namespace yaze::editor
