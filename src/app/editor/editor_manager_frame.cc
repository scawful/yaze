#include "app/editor/editor_manager.h"
#include "app/editor/menu/published_beta_panel.h"
#include "app/editor/system/session/oracle_run.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/annotation/annotation_store_registry.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/system/emulator_runtime_policy.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/gfx/debug/performance/performance_dashboard.h"
#include "app/gui/animation/animator.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/platform/timing.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IOS
#include "app/editor/graphics/graphics_editor.h"
#include "app/platform/ios/ios_platform_state.h"
#endif
#endif
#include "app/testing/test_manager.h"
#include "imgui/imgui_internal.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace editor {

namespace detail {
void SyncViewPreferencesForFrame(EditorManager* manager);
}  // namespace detail

namespace {

void UpdateBuildWorkflowStatus(StatusBar* status_bar,
                               ProjectManagementPanel* project_panel,
                               const ProjectWorkflowStatus& status) {
  ContentRegistry::Context::SetBuildWorkflowStatus(status);
  if (status_bar != nullptr) {
    status_bar->SetBuildStatus(status);
  }
  if (project_panel != nullptr) {
    project_panel->SetBuildStatus(status);
  }
}

void AppendWorkflowHistoryEntry(const std::string& kind,
                                const ProjectWorkflowStatus& status,
                                const std::string& output_log) {
  ContentRegistry::Context::AppendWorkflowHistory(
      {.kind = kind,
       .status = status,
       .output_log = output_log,
       .timestamp = std::chrono::system_clock::now()});
}

}  // namespace

/**
 * @brief Main update loop for the editor application
 *
 * DELEGATION FLOW:
 * 1. Update timing manager for accurate delta time
 * 2. Draw popups (PopupManager) - modal dialogs across all sessions
 * 3. Execute shortcuts (ShortcutManager) - keyboard input handling
 * 4. Draw toasts (ToastManager) - user notifications
 * 5. Iterate all sessions and update active editors
 * 6. Draw session UI (SessionCoordinator) - session switcher, manager
 * 7. Draw sidebar (WorkspaceWindowManager) - card-based editor UI
 *
 * Note: EditorManager retains the main loop to coordinate multi-session
 * updates, but delegates specific drawing/state operations to specialized
 * components.
 */
absl::Status EditorManager::Update() {
  ProcessInput();
  UpdateEditorState();
  DrawInterface();
  DrawUiAreaAnnotatorOverlay();

  return status_;
}

void EditorManager::HandleHostVisibilityChanged(bool visible) {
  // Space/focus transitions can leave mid-animation surfaces ghosted.
  // Reset transient animation state to a stable endpoint.
  gui::GetAnimator().ClearWorkspaceTransitionState();
  if (right_drawer_manager_) {
    right_drawer_manager_->OnHostVisibilityChanged(visible);
  }
}

void EditorManager::ProcessInput() {
  // Update timing manager for accurate delta time across the application
  TimingManager::Get().Update();

  // Execute keyboard shortcuts (registered via ShortcutConfigurator)
  ExecuteShortcuts(shortcut_manager_);
}

void EditorManager::UpdateEditorState() {
  status_ = absl::OkStatus();
  PollProjectWorkflowTasks();
  PollExternalRomChange();
  // Closing a save question ends that save without calling it again.
  if (before_saved_file_)
    SettleSavedFile(absl::CancelledError()).IgnoreError();
  PollProjectAssets();
  PollProjectRegistryChange();
  PollCanvasAnnotationsChange();
  PollProposalInbox();
  PollLocalUpdateChannel();
  RefreshWorkflowActionsIfChanged();
  // Check for layout rebuild requests and execute if needed (delegated to LayoutCoordinator)
  bool is_emulator_visible =
      ui_coordinator_ && ui_coordinator_->IsEmulatorVisible();
  EditorType current_type =
      current_editor_ ? current_editor_->type() : EditorType::kUnknown;
  layout_coordinator_.ProcessLayoutRebuild(current_type, is_emulator_visible);

  // Periodic user settings auto-save
  if (settings_dirty_) {
    const float elapsed = TimingManager::Get().GetElapsedTime();
    if (elapsed - settings_dirty_timestamp_ >= 1.0f) {
      auto save_status = user_settings_.Save();
      if (!save_status.ok()) {
        LOG_WARN("EditorManager", "Failed to save user settings: %s",
                 save_status.ToString().c_str());
      }
      settings_dirty_ = false;
    }
  }

  detail::SyncViewPreferencesForFrame(this);

  // Update agent editor dashboard
  status_ = agent_ui_->Update();

  // Ensure TestManager always has the current ROM
  static Rom* last_test_rom = nullptr;
  auto* current_rom = GetCurrentRom();
  if (last_test_rom != current_rom) {
    LOG_DEBUG(
        "EditorManager",
        "EditorManager::Update - ROM changed, updating TestManager: %p -> %p",
        (void*)last_test_rom, (void*)current_rom);
    test::TestManager::Get().SetCurrentRom(current_rom);
    last_test_rom = current_rom;
  }

  // Autosave uses the same guarded serialization, validation, backup, and
  // atomic commit pipeline as an explicit save. Writing Rom::SaveToFile here
  // would skip editor model serialization and could persist a partially
  // failed buffer while clearing its dirty bit.
  const bool current_session_has_unsaved_work =
      current_rom && SessionHasPendingUnsavedWork(GetCurrentSessionIndex());
  const auto* current_session =
      session_coordinator_ ? session_coordinator_->GetActiveRomSession()
                           : nullptr;
  const bool backup_restore_requires_explicit_save =
      current_session != nullptr && current_session->backup_restore_pending;
  if (user_settings_.prefs().autosave_enabled &&
      current_session_has_unsaved_work &&
      !backup_restore_requires_explicit_save) {
    autosave_timer_ += ImGui::GetIO().DeltaTime;
    if (autosave_timer_ >= user_settings_.prefs().autosave_interval) {
      autosave_timer_ = 0.0f;
      auto st = AutosaveActiveSession();
      if (st.ok()) {
        toast_manager_.Show("Autosave completed", editor::ToastType::kSuccess);
      } else if (absl::IsCancelled(st)) {
        toast_manager_.Show("Autosave paused: confirmation required",
                            editor::ToastType::kWarning, 5.0f);
      } else {
        toast_manager_.Show(
            absl::StrFormat("Autosave failed: %s", st.message()),
            editor::ToastType::kError, 5.0f);
      }
    }
  } else {
    autosave_timer_ = 0.0f;
  }

  // Update ROM & project context for agent UI (works for ROM-less projects too)
  agent_ui_->SetProjectContext(&current_project_);
  if (current_rom && current_rom->is_loaded()) {
    agent_ui_->SetRomContext(current_rom);
    if (auto* editor_set = GetCurrentEditorSet()) {
      agent_ui_->SetAsarWrapperContext(editor_set->GetAsarWrapper());
      // Backend-agnostic symbol feed. Works for ASAR and z3dk alike; tools
      // prefer this pointer over reaching through the wrapper.
      agent_ui_->SetAssemblySymbolTableContext(
          &editor_set->GetAssemblySymbols());
    }
  } else {
    agent_ui_->SetRomContext(nullptr);
  }

  // Delegate session updates to SessionCoordinator
  if (session_coordinator_) {
    const auto owner_id = session_coordinator_->GetActiveSessionId();
    session_coordinator_->UpdateSessions();

    // Dungeon activation changes the active editor list. Consume navigation
    // only after transient session iteration has restored the original owner.
    auto* owner = session_coordinator_->GetActiveRomSession();
    int room = -1;
    int entrance = -1;
    for (size_t i = 0; i < session_coordinator_->GetActiveSessionCount(); ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      if (!session)
        continue;
      auto* world = static_cast<OverworldEditor*>(
          session->editors.GetExistingEditor(EditorType::kOverworld));
      if (!world)
        continue;
      // Cancel background requests so they cannot fire on a later tab switch.
      const int requested_room = std::exchange(world->jump_to_tab_, -1);
      const int requested_entrance =
          std::exchange(world->jump_to_entrance_, -1);
      if (session == owner && session->session_id() == owner_id &&
          session->rom.is_loaded() && world->rom() == &session->rom &&
          *world->active()) {
        room = requested_room;
        entrance = requested_entrance;
      }
    }
    if (room < 0 && entrance < 0)
      return;
    if (room >= 0 && entrance >= 0) {
      toast_manager_.Show("Select a single entrance or return.",
                          ToastType::kWarning);
      return;
    }
    if (entrance >= 0) {
      const auto layout = zelda3::ResolveEntranceLayout(
          owner->rom.vector(), zelda3::EntranceLayoutAccess::kInspect);
      if (!layout.ok() ||
          entrance >= zelda3::ActiveRegularEntranceCount(*layout)) {
        toast_manager_.Show("This entrance is unavailable in the current ROM.",
                            ToastType::kWarning);
        return;
      }
    }
    const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
    if (!loaded.ok()) {
      toast_manager_.Show(std::string(loaded.message()), ToastType::kError);
      return;
    }
    if (session_coordinator_->GetActiveRomSession() != owner ||
        session_coordinator_->GetActiveSessionId() != owner_id)
      return;
    auto* dungeon = owner->editors.GetDungeonEditor();
    if (!dungeon || dungeon->rom() != &owner->rom ||
        room >= dungeon->TotalRoomCount()) {
      toast_manager_.Show("Interior target unavailable.", ToastType::kWarning);
      return;
    }
    SwitchToEditor(EditorType::kDungeon, true);
    if (session_coordinator_->GetActiveRomSession() != owner ||
        session_coordinator_->GetActiveSessionId() != owner_id ||
        owner->editors.GetDungeonEditor() != dungeon)
      return;
    if (entrance >= 0)
      dungeon->OpenRegularEntrance(entrance);
    else
      dungeon->add_room(room);
  }
}

void EditorManager::PollProjectWorkflowTasks() {
  auto& intent = oracle_run::pending;
  intent.Observe(this, active_project_context_session_id_.value_or(SIZE_MAX),
                 current_project_.filepath);
  if (!active_project_context_session_id_.has_value() ||
      current_project_.filepath.empty()) {
    return;
  }

  const auto poll = project_manager_.PollProjectBuildForViewer(
      *active_project_context_session_id_, current_project_.filepath);

  if (poll.has_active_operation &&
      poll.owner_session_id != *active_project_context_session_id_) {
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus("Build running elsewhere",
                        "Another project session is building in the background",
                        ProjectWorkflowState::kRunning, "", false));
    return;
  }

  if (!poll.has_active_operation &&
      ContentRegistry::Context::build_workflow_status().summary ==
          "Build running elsewhere") {
    if (!poll.owner_last_result.has_value()) {
      UpdateBuildWorkflowStatus(
          &status_bar_, project_management_panel_.get(),
          ProjectWorkflowStatus{.visible = false,
                                .state = ProjectWorkflowState::kIdle});
    }
  }

  if (poll.has_active_operation &&
      poll.owner_session_id == *active_project_context_session_id_) {
    const auto& snapshot = poll.task_snapshot;
    const bool verified_success =
        poll.newly_finished &&
        poll.finished.terminal_state == ProjectBuildTerminalState::kSucceeded;
    const bool verified_failure =
        poll.newly_finished &&
        poll.finished.terminal_state != ProjectBuildTerminalState::kSucceeded;
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus(
            snapshot.running       ? "Build running"
            : verified_success     ? "Build succeeded"
            : verified_failure     ? "Build failed"
            : snapshot.status.ok() ? "Build running"
                                   : "Build failed",
            snapshot.output_tail.empty()
                ? (snapshot.running
                       ? std::string(
                             "Running the configured project build command")
                       : std::string(snapshot.status.message()))
                : snapshot.output_tail,
            snapshot.running       ? ProjectWorkflowState::kRunning
            : verified_success     ? ProjectWorkflowState::kSuccess
            : verified_failure     ? ProjectWorkflowState::kFailure
            : snapshot.status.ok() ? ProjectWorkflowState::kRunning
                                   : ProjectWorkflowState::kFailure,
            snapshot.output_tail, snapshot.running));
    if (project_management_panel_) {
      project_management_panel_->SetBuildLogOutput(snapshot.output);
    }
    ContentRegistry::Context::SetBuildWorkflowLog(snapshot.output);
  } else if (poll.owner_last_result.has_value()) {
    const auto& finished = *poll.owner_last_result;
    const bool succeeded =
        finished.terminal_state == ProjectBuildTerminalState::kSucceeded;
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus(succeeded ? "Build succeeded" : "Build failed",
                        std::string(finished.process_status.message()),
                        succeeded ? ProjectWorkflowState::kSuccess
                                  : ProjectWorkflowState::kFailure,
                        finished.output_tail, false));
    if (project_management_panel_) {
      project_management_panel_->SetBuildLogOutput(finished.output_log);
    }
    ContentRegistry::Context::SetBuildWorkflowLog(finished.output_log);
  }

  if (!poll.newly_finished ||
      poll.owner_session_id != *active_project_context_session_id_) {
    return;
  }

  const auto& finished = poll.finished;
  const bool launch = intent.Take(
      finished.attempt_id,
      finished.terminal_state == ProjectBuildTerminalState::kSucceeded &&
          finished.run_eligible &&
          finished.origin.session_id == GetCurrentSessionId());
  if (finished.terminal_state != ProjectBuildTerminalState::kSucceeded) {
    AppendWorkflowHistoryEntry(
        "Build",
        MakeBuildStatus(
            "Build failed", std::string(finished.process_status.message()),
            ProjectWorkflowState::kFailure, finished.output_tail, false),
        finished.output_log);
    toast_manager_.Show(
        absl::StrFormat("Build failed: %s", finished.process_status.message()),
        finished.process_status.code() == absl::StatusCode::kCancelled
            ? ToastType::kInfo
            : ToastType::kError);
    return;
  }

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  if (finished.run_eligible && session_coordinator_ &&
      finished.origin.session_id == GetCurrentSessionId() &&
      finished.origin.project_descriptor_path == current_project_.filepath) {
    auto* session = session_coordinator_->GetActiveRomSession();
    auto* editors = GetCurrentEditorSet();
    auto* dungeon = editors ? editors->GetDungeonEditor() : nullptr;
    if (session && session->session_id() == finished.origin.session_id &&
        session->project_context && dungeon) {
      const auto refresh = core::HackManifest::RefreshPublishedCartBinding(
          current_project_, *session->project_context, finished.output_sha256,
          dungeon->HasUnpublishedMinecartTrackChanges() ||
              dungeon->HasIndependentProjectDraftChanges());
      if (!refresh.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Cart source unchanged: %s", refresh.message()),
            ToastType::kWarning);
      }
    }
  }
#endif
  AppendWorkflowHistoryEntry(
      "Build",
      MakeBuildStatus(
          "Build succeeded",
          finished.output_tail.empty() ? std::string("Project build completed")
                                       : finished.output_tail,
          ProjectWorkflowState::kSuccess, finished.output_tail, false),
      finished.output_log);
  if (launch) {
    // The user may have edited, switched documents, or received a new
    // external save while the build was running. Never save or retry here.
    oracle_run::StrictRun strict;
    (void)RunCurrentProject();
    return;
  }
  toast_manager_.Show(finished.output_tail.empty()
                          ? "Project build completed"
                          : absl::StrFormat("Project build completed: %s",
                                            finished.output_tail),
                      ToastType::kSuccess);
}

void EditorManager::DrawInterface() {
  // Load options are drawn before the startup surface and workspace windows.
  // A welcome-screen open moves that surface to the editor underneath the
  // dialog, so bring the dialog back to the front after those windows exist.
  absl::Cleanup keep_load_options_in_front = [this] {
    if (!show_rom_load_options_ || ImGui::GetCurrentContext() == nullptr) {
      return;
    }
    const std::string title =
        absl::StrFormat("%s ROM Load Options", ICON_MD_SETTINGS);
    // Display order only. SetWindowFocus clears the button press that this
    // frame is still handling.
    if (ImGuiWindow* window = ImGui::FindWindowByName(title.c_str())) {
      ImGui::BringWindowToDisplayFront(window);
    }
  };

  // Draw editor selection dialog (managed by UICoordinator)
  if (ui_coordinator_ && ui_coordinator_->IsEditorSelectionVisible()) {
    dashboard_panel_->Show();
    dashboard_panel_->Draw();
    if (!dashboard_panel_->IsVisible()) {
      ui_coordinator_->SetEditorSelectionVisible(false);
    }
  }

  // Draw ROM load options dialog (ZSCustomOverworld, feature flags, project)
  if (show_rom_load_options_ && !RomLoadOptionsMatchCurrentSession()) {
    const bool finish_current_open =
        !rom_load_options_dialog_.reviewing() && rom_load_options_owner_ &&
        rom_load_options_owner_->session_id == GetCurrentSessionId();
    CloseRomLoadOptions("its session or ROM file is no longer active");
    if (finish_current_open) {
      ShowPostLoadSurface();
    }
  }
  if (show_rom_load_options_) {
    rom_load_options_dialog_.Draw(&show_rom_load_options_);
  }

  // Draw window browser (managed by UICoordinator)
  if (ui_coordinator_ && ui_coordinator_->IsWindowBrowserVisible()) {
    bool show = true;
    if (activity_bar_) {
      activity_bar_->DrawWindowBrowser(GetCurrentSessionId(), &show);
    }
    if (!show) {
      ui_coordinator_->SetWindowBrowserVisible(false);
    }
  }

  // Draw background grid effects
  if (ui_coordinator_) {
    ui_coordinator_->DrawBackground();
  }

  // Draw UICoordinator UI components (Welcome Screen, Command Palette, etc.)
  if (ui_coordinator_) {
    ui_coordinator_->DrawAllUI();
  }

  auto build_root_switcher_config = [&]() -> RootWorkspaceSwitcherConfig {
    RootWorkspaceSwitcherConfig config;
    const size_t session_id = GetCurrentSessionId();
    auto* current_rom = GetCurrentRom();
    const bool rom_loaded = current_rom && current_rom->is_loaded();
    const std::string active_category = window_manager_.GetActiveCategory();

    config.categories = EditorRegistry::GetAllEditorCategories();
    if (active_category != WorkspaceWindowManager::kDashboardCategory) {
      config.active_category = active_category;
    }
    if (current_editor_) {
      config.active_editor_label =
          EditorRegistry::GetEditorCategory(current_editor_->type());
    } else {
      config.active_editor_label = config.active_category;
    }
    if (config.active_editor_label ==
        WorkspaceWindowManager::kDashboardCategory) {
      config.active_editor_label.clear();
    }

    config.has_rom = rom_loaded;
    config.dungeon_available = rom_loaded && (GetCurrentEditorSet() != nullptr);
    if (auto* editor_set = GetCurrentEditorSet()) {
      if (auto* dungeon_editor = static_cast<DungeonEditorV2*>(
              editor_set->GetExistingEditor(EditorType::kDungeon))) {
        config.dungeon_workbench_mode =
            dungeon_editor->IsWorkbenchWorkflowEnabled();
      } else {
        config.dungeon_workbench_mode =
            core::FeatureFlags::get().dungeon.kUseWorkbench &&
            window_manager_.IsWindowOpen(session_id, "dungeon.workbench");
      }
    }
    config.sidebar_visible = window_manager_.IsSidebarVisible();
    config.proposal_inbox_available =
        proposal_inbox_ != nullptr && current_project_.project_opened() &&
        IsCurrentProjectContextOwnedBySession(session_id);
    config.proposal_inbox_count = status_bar_.proposal_inbox_count_for_test();
    config.proposal_workbench_available =
        window_manager_.GetWindowDescriptor(session_id, "proposal.workbench") !=
        nullptr;
    config.proposal_workbench_open =
        window_manager_.IsWindowOpen(session_id, "proposal.workbench");

    config.on_select_category = [this](const std::string& category) {
      if (ui_coordinator_) {
        ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
        ui_coordinator_->SetEditorSelectionVisible(false);
      }
      if (category == "Agent") {
        window_manager_.SetActiveCategory(category);
#ifdef YAZE_BUILD_AGENT_UI
        ShowAIAgent();
#endif
        return;
      }
      const EditorType type =
          EditorRegistry::GetEditorTypeFromCategory(category);
      if (type != EditorType::kSettings && type != EditorType::kUnknown) {
        SwitchToEditor(type, /*force_visible=*/true);
      }
    };

    config.on_set_dungeon_workflow_mode = [this](bool workbench_mode) {
      if (ui_coordinator_) {
        ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
      }
      if (window_manager_.GetActiveCategory() != "Dungeon") {
        SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);
      }
      if (auto* editor_set = GetCurrentEditorSet()) {
        if (auto* dungeon_editor = editor_set->GetEditorAs<DungeonEditorV2>(
                EditorType::kDungeon)) {
          dungeon_editor->QueueWorkbenchWorkflowMode(workbench_mode);
        }
      }
    };

    config.is_window_open = [this, session_id](const std::string& window_id) {
      return window_manager_.IsWindowOpen(session_id, window_id);
    };

    config.on_toggle_window = [this, session_id](const std::string& window_id) {
      if (ui_coordinator_) {
        ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
      }
      const bool switching_to_dungeon =
          window_id.rfind("dungeon.", 0) == 0 &&
          window_manager_.GetActiveCategory() != "Dungeon";
      if (switching_to_dungeon) {
        SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);
        window_manager_.OpenWindow(session_id, window_id);
      } else {
        window_manager_.ToggleWindow(session_id, window_id);
      }
    };

    config.on_open_proposals_inbox = [this]() {
      OpenProposalInbox();
    };

    config.on_toggle_proposal_workbench = [this, session_id]() {
      if (window_manager_.IsWindowOpen(session_id, "proposal.workbench")) {
        window_manager_.CloseWindow(session_id, "proposal.workbench");
      } else {
        OpenProposalWorkbench();
      }
    };

    config.on_toggle_activity_bar = [this]() {
      window_manager_.ToggleSidebarVisibility();
    };

    config.on_open_window_browser = [this]() {
      if (ui_coordinator_) {
        ui_coordinator_->ShowWindowBrowser();
      } else {
        window_manager_.TriggerShowWindowBrowser();
      }
    };

    config.on_open_project_dashboard = [this]() {
      if (current_project_.project_opened()) {
        ShowProjectManagement();
      } else if (ui_coordinator_ && GetCurrentRom() &&
                 GetCurrentRom()->is_loaded()) {
        ui_coordinator_->ShowEditorSelection();
      } else {
        ShowProjectManagement();
      }
    };

    config.on_open_rom_library = [this]() {
      auto* rom = GetCurrentRom();
      if (rom && rom->is_loaded()) {
        if (ui_coordinator_) {
          ui_coordinator_->ShowEditorSelection();
        }
      } else if (ui_coordinator_) {
        ui_coordinator_->SetWelcomeScreenManuallyClosed(false);
        ui_coordinator_->SetStartupSurface(StartupSurface::kWelcome);
      }
    };

    config.has_project = current_project_.project_opened();
    config.on_build_project = [this]() {
      QueueBuildCurrentProject();
    };
    config.on_run_project = [this]() {
      (void)RunCurrentProject();
    };
    config.on_open_session_switcher = [this]() {
      if (ui_coordinator_) {
        ui_coordinator_->ShowSessionSwitcher();
      }
    };
    config.on_open_command_palette = [this]() {
      if (ui_coordinator_) {
        ui_coordinator_->ShowCommandPalette();
      }
    };

    return config;
  };

  // Handle Welcome screen early-exit for rendering
  if (ui_coordinator_ && ui_coordinator_->ShouldShowWelcome()) {
    if (right_drawer_manager_) {
      // Close drawers left over from an editor only when the Welcome screen
      // replaces the editor surface. Closing them every frame made every
      // drawer opened from the Welcome screen (File > Settings, Ctrl/Cmd+,,
      // the drawers button) close again before it was drawn. The Welcome
      // screen already lays itself out around the drawer width
      // (GetRightLayoutOffset).
      if (!welcome_was_shown_) {
        right_drawer_manager_->CloseDrawer();
      }
      right_drawer_manager_->SetRom(GetCurrentRom());
      right_drawer_manager_->Draw();
    }
    if (status_bar_.has_notification_for_test() &&
        user_settings_.prefs().show_status_bar) {
      status_bar_.SetRootWorkspaceSwitcher(build_root_switcher_config());
      status_bar_.SetRom(GetCurrentRom());
      status_bar_.SetEnabled(true);
      status_bar_.Draw();
    }
    welcome_was_shown_ = true;
    return;
  }
  welcome_was_shown_ = false;

  DrawSecondaryWindows();
  UpdateSystemUIs();
  RunEmulator();

#if defined(__APPLE__) && TARGET_OS_IOS
  if (TabletCanvasActive() && GetCurrentRom() && GetCurrentRom()->is_loaded()) {
    const auto safe = platform::ios::GetSafeAreaInsets();
    const auto* viewport = ImGui::GetMainViewport();
    const float top = std::max(safe.top, platform::ios::GetOverlayTopInset());
    ImGui::SetNextWindowPos(
        {viewport->Pos.x + safe.left, viewport->Pos.y + top});
    ImGui::SetNextWindowSize(
        {std::max(1.f, viewport->Size.x - safe.left - safe.right),
         std::max(1.f, viewport->Size.y - top - safe.bottom)});
    constexpr auto flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##iPadEditingCanvas", nullptr, flags)) {
      ImGui::PushID(static_cast<int>(current_editor_->type()));
      if (current_editor_->type() == EditorType::kOverworld) {
        static_cast<OverworldEditor*>(current_editor_)->DrawTabletMap();
      } else if (current_editor_->type() == EditorType::kDungeon) {
        static_cast<DungeonEditorV2*>(current_editor_)->DrawTabletRoom();
      } else if (current_editor_->type() == EditorType::kGraphics) {
        auto* graphics = static_cast<GraphicsEditor*>(current_editor_);
        graphics->Update().IgnoreError();
        if (auto* pixels = graphics->pixel_editor())
          pixels->DrawTabletSurface();
      } else if (current_editor_->type() == EditorType::kPalette) {
        // The native, scrollable palette is presented above this empty host.
        // Never draw a second interactive panel underneath it.
      }
      ImGui::PopID();
    }
    ImGui::End();
    return;
  }
  SetTabletCanvas(false);
#endif

  const bool prefer_dashboard_only =
      dashboard_mode_override_ == StartupVisibility::kShow &&
      startup_editor_hint_.empty() && startup_panel_hints_.empty();
  const Rom* loaded_rom = GetCurrentRom();
  const bool has_loaded_rom = loaded_rom != nullptr && loaded_rom->is_loaded();
  std::string sidebar_category = window_manager_.GetActiveCategory();
  if (!prefer_dashboard_only && has_loaded_rom && sidebar_category.empty()) {
    sidebar_category = GetPreferredStartupCategory(
        "", EditorRegistry::GetAllEditorCategories());
    if (!sidebar_category.empty()) {
      window_manager_.SetActiveCategory(sidebar_category, /*notify=*/false);
      SyncEditorContextForCategory(sidebar_category);
      auto it =
          user_settings_.prefs().panel_visibility_state.find(sidebar_category);
      if (it != user_settings_.prefs().panel_visibility_state.end()) {
        window_manager_.RestoreVisibilityState(
            window_manager_.GetActiveSessionId(), it->second);
      }
    }
  }

  // Draw right panel
  if (right_drawer_manager_) {
    right_drawer_manager_->SetRom(GetCurrentRom());
    right_drawer_manager_->Draw();
  }

  // Draw sidebar
  if (ui_coordinator_ && ui_coordinator_->IsPanelSidebarVisible()) {
    static const std::vector<std::string> kAllCategories =
        EditorRegistry::GetAllEditorCategories();
    const auto& all_categories = kAllCategories;
    std::unordered_set<std::string> active_editor_categories;

    if (auto* current_editor_set = GetCurrentEditorSet()) {
      if (session_coordinator_) {
        for (size_t session_idx = 0;
             session_idx < session_coordinator_->GetTotalSessionCount();
             ++session_idx) {
          auto* session = static_cast<RomSession*>(
              session_coordinator_->GetSession(session_idx));
          if (!session || !session->rom.is_loaded()) {
            continue;
          }

          for (auto* editor : session->editors.active_editors_) {
            if (*editor->active() && IsPanelBasedEditor(editor->type())) {
              std::string category =
                  EditorRegistry::GetEditorCategory(editor->type());
              active_editor_categories.insert(category);
            }
          }
        }

        if (ui_coordinator_->IsEmulatorVisible()) {
          active_editor_categories.insert("Emulator");
        }
      }
    }

    auto has_rom_callback = [this]() -> bool {
      auto* rom = GetCurrentRom();
      return rom && rom->is_loaded();
    };

    if (activity_bar_ && ui_coordinator_->ShouldShowActivityBar()) {
      auto is_rom_dirty_callback = [this]() -> bool {
        auto* rom = GetCurrentRom();
        return rom && rom->is_loaded() && rom->dirty();
      };
      auto pending_dungeon_rooms_callback = [this]() -> int {
        if (auto* editor_set = GetCurrentEditorSet()) {
          if (auto* dungeon_editor = editor_set->GetEditorAs<DungeonEditorV2>(
                  EditorType::kDungeon)) {
            return dungeon_editor->PendingRoomCount();
          }
        }
        return 0;
      };
      activity_bar_->Render(GetCurrentSessionId(), sidebar_category,
                            all_categories, active_editor_categories,
                            has_rom_callback, is_rom_dirty_callback,
                            pending_dungeon_rooms_callback);
    }
  }

  // Update and draw status bar
  status_bar_.SetRom(GetCurrentRom());
  if (session_coordinator_) {
    const size_t session_index = GetCurrentSessionIndex();
    const size_t session_count = session_coordinator_->GetActiveSessionCount();
    status_bar_.SetSessionInfo(
        session_index, session_count,
        session_count > 1 ? session_coordinator_->GetActiveSessionTitle()
                          : std::string{});
  }

  status_bar_.ClearAgentInfo();
  if (!current_project_.project_opened()) {
    status_bar_.ClearProjectWorkflowStatus();
  }

  // Editor-aware context: let the active editor push its own mode/custom
  // segments for this frame without wiping event-driven cursor/selection/zoom
  // state that older editors still publish through the event bus.
  status_bar_.ClearEditorContributions();
  if (current_editor_) {
    if (ui_coordinator_ && GetCurrentRom() && GetCurrentRom()->is_loaded() &&
        (current_editor_->type() == EditorType::kDungeon ||
         current_editor_->type() == EditorType::kOverworld)) {
      StatusBarSegmentOptions report;
      report.label_override = ICON_MD_FLAG " Report";
      report.tooltip = "Report this room or map with a screenshot";
      report.on_click = [this]() {
        ui_coordinator_->ui_friction_reporter().BeginSceneReport(
            SessionHasPendingUnsavedWork(GetCurrentSessionIndex()));
      };
      status_bar_.SetCustomSegment("Report", "", std::move(report));
    }
    current_editor_->ContributeStatus(&status_bar_);

    StatusBarSegmentOptions editor_opts;
    editor_opts.tooltip = "Click to switch editor (Ctrl+E)";
    editor_opts.on_click = [this]() {
      if (ui_coordinator_) {
        ui_coordinator_->ShowEditorSelection();
      }
    };
    status_bar_.SetActiveEditor(
        EditorRegistry::GetEditorCategory(current_editor_->type()),
        std::move(editor_opts));
  } else {
    status_bar_.ClearActiveEditor();
  }

  const size_t session_index = GetCurrentSessionIndex();
  if (SessionHasPendingUnsavedWork(session_index)) {
    StatusBarSegmentOptions dirty_opts;
    dirty_opts.tooltip = absl::StrFormat(
        "%s. Click to save.", DescribePendingUnsavedWork(session_index));
    dirty_opts.on_click = [this]() {
      auto status = SaveCurrentSession();
      if (!absl::IsCancelled(status) && !status.ok()) {
        toast_manager_.Show(std::string(status.message()), ToastType::kError);
      }
    };
    status_bar_.SetDirtyScope(CompactPendingUnsavedWorkLabel(session_index),
                              std::move(dirty_opts));
  } else {
    status_bar_.ClearDirtyScope();
  }

  if (right_drawer_manager_ && right_drawer_manager_->IsDrawerExpanded()) {
    const auto active = right_drawer_manager_->GetActiveDrawer();
    if (active != RightDrawerManager::DrawerType::kNone) {
      StatusBarSegmentOptions drawer_opts;
      drawer_opts.tooltip =
          "Right sidebar open — Esc closes, View > Right Sidebar toggles";
      status_bar_.SetCustomSegment("Drawer", GetDrawerTypeName(active),
                                   std::move(drawer_opts));
    }
  }
  UpdateLiveSyncStatusBarSegment();

  const RootWorkspaceSwitcherConfig root_switcher_config =
      build_root_switcher_config();
  status_bar_.SetRootWorkspaceSwitcher(root_switcher_config);
  status_bar_.SetUiAnnotateCallback([this]() {
    if (ui_area_annotator_.is_capturing()) {
      ui_area_annotator_.CancelCapture();
    } else {
      ui_area_annotator_.StartCapture();
    }
  });
  status_bar_.SetUiAnnotateState(
      ui_area_annotator_.is_capturing(),
      static_cast<int>(ui_area_annotator_.annotations().size()));
  status_bar_.Draw();

  const bool activity_bar_hidden =
      !activity_bar_ || !window_manager_.IsSidebarVisible() ||
      !ui_coordinator_ || !ui_coordinator_->ShouldShowActivityBar();
  const bool status_bar_hidden = !status_bar_.IsEnabled();
  if (activity_bar_hidden && status_bar_hidden && ui_coordinator_) {
    ui_coordinator_->DrawCornerRootSwitcherPill(root_switcher_config);
  }

  // Check if ROM is loaded before drawing panels
  auto* current_editor_set = GetCurrentEditorSet();
  if (!current_editor_set || !GetCurrentRom()) {
    if (window_manager_.GetActiveCategory() == "Agent") {
      window_manager_.DrawVisibleWindows();
    }
    return;
  }

  // Central workspace window drawing
  RestoreProjectViews();
  window_manager_.DrawVisibleWindows();

  // The Performance Dashboard is rendered by DrawSecondaryWindows below, which
  // also drives Update() and syncs the visibility flag back. Rendering here as
  // well gave a second Begin/End on the same window name every frame, stacking
  // duplicate metrics, memory blocks and frame plots with colliding plot IDs.

  // Draw SessionCoordinator UI components
  if (session_coordinator_) {
    session_coordinator_->DrawSessionSwitcher();
    session_coordinator_->DrawSessionManager();
    session_coordinator_->DrawSessionRenameDialog();
  }
}

void EditorManager::DrawMainMenuBar() {
  if (ImGui::BeginMenuBar()) {
    const bool sidebar_visible = window_manager_.IsSidebarVisible();
    const char* icon = sidebar_visible ? ICON_MD_MENU_OPEN : ICON_MD_MENU;
    const char* tooltip = sidebar_visible ? "Hide Activity Bar (Ctrl+B)"
                                          : "Show Activity Bar (Ctrl+B)";
    if (ui_coordinator_ && ui_coordinator_->DrawMenuBarIconButton(
                               icon, tooltip, sidebar_visible)) {
      window_manager_.ToggleSidebarVisibility();
    }

    // Delegate menu building to MenuOrchestrator
    if (menu_orchestrator_) {
      auto* beta = PublishedBetaPanel::ForLauncher();
      if (beta) {
        beta->Update(
            *this, [this]() { return HasUnsavedWorkForExternalReload(); },
            project_manager_.HasActiveProjectBuildForOrigin(
                GetCurrentSessionId(), current_project_.filepath),
            [this]() -> std::string {
              const auto result = project_manager_.ValidateProjectRunSelection(
                  MakeProjectRunPrepareInputs());
              return result.ok() ? std::string{}
                                 : std::string(result.status().message());
            });
      }
      menu_orchestrator_->BuildMainMenu();
      // Keep one report action available in layouts without the status bar.
      if (!status_bar_.IsEnabled() && ui_coordinator_ && current_editor_ &&
          GetCurrentRom() && GetCurrentRom()->is_loaded() &&
          (current_editor_->type() == EditorType::kDungeon ||
           current_editor_->type() == EditorType::kOverworld)) {
        if (ImGui::SmallButton(ICON_MD_FLAG " Report")) {
          ui_coordinator_->ui_friction_reporter().BeginSceneReport(
              SessionHasPendingUnsavedWork(GetCurrentSessionIndex()));
        }
        gui::AutoRegisterLastItem("button", "Report");
        ImGui::SetItemTooltip("Report this room or map with a screenshot");
      }
      if (beta)
        beta->Draw(*this);
    }

    // Delegate menu bar extras to UICoordinator
    if (ui_coordinator_) {
      ui_coordinator_->DrawMenuBarExtras();
    }

    ImGui::EndMenuBar();
  }
}

void EditorManager::DrawSecondaryWindows() {
  DrawPrivateRomDiffForReview();

  // ImGui debug windows
  if (ui_coordinator_) {
    if (ui_coordinator_->IsImGuiDemoVisible()) {
      bool visible = true;
      ImGui::ShowDemoWindow(&visible);
      if (!visible)
        ui_coordinator_->SetImGuiDemoVisible(false);
    }

    if (ui_coordinator_->IsImGuiMetricsVisible()) {
      bool visible = true;
      ImGui::ShowMetricsWindow(&visible);
      if (!visible)
        ui_coordinator_->SetImGuiMetricsVisible(false);
    }
  }

  // Legacy window-based editors
  if (auto* editor_set = GetCurrentEditorSet()) {
    bool* hex_visibility =
        window_manager_.GetWindowVisibilityFlag("memory.hex_editor");
    if (hex_visibility) {
      if (auto* editor = editor_set->GetEditor(EditorType::kHex)) {
        // Keep the legacy panel visibility flag in sync with the window close
        // button (ImGui::Begin will toggle Editor::active_).
        editor->set_active(*hex_visibility);
        editor->Update();
        *hex_visibility = *editor->active();
      }
    }

    if (ui_coordinator_ && ui_coordinator_->IsAsmEditorVisible()) {
      if (auto* editor = editor_set->GetEditor(EditorType::kAssembly)) {
        editor->set_active(true);
        editor->Update();
        if (!*editor->active()) {
          ui_coordinator_->SetAsmEditorVisible(false);
        }
      }
    }
  }

  // Project and performance tools
  project_file_editor_.Draw();
  const bool project_editor_active = project_file_editor_.is_active();
  if (project_editor_active || was_project_editor_active_) {
    CaptureActiveProjectEditingState();
    was_project_editor_active_ = project_editor_active;
  }

  if (ui_coordinator_ && ui_coordinator_->IsPerformanceDashboardVisible()) {
    gfx::PerformanceDashboard::Get().SetVisible(true);
    gfx::PerformanceDashboard::Get().Update();
    gfx::PerformanceDashboard::Get().Render();
    if (!gfx::PerformanceDashboard::Get().IsVisible()) {
      ui_coordinator_->SetPerformanceDashboardVisible(false);
    }
  }

#if defined(YAZE_ENABLE_TESTING) || \
    (defined(IMGUI_ENABLE_TEST_ENGINE) && IMGUI_ENABLE_TEST_ENGINE)
  if (ui_coordinator_ && ui_coordinator_->IsTestDashboardVisible()) {
    bool visible = true;
    test::TestManager::Get().UpdateResourceStats();
    test::TestManager::Get().DrawTestDashboard(&visible);
    ui_coordinator_->SetTestDashboardVisible(visible);
  }
#endif
}

void EditorManager::UpdateSystemUIs() {
  // Update proposal drawer context
  proposal_drawer_.SetRom(GetCurrentRom());

  // Agent UI popups
  agent_ui_->DrawPopups();

  // Resource label management
  if (ui_coordinator_ && ui_coordinator_->IsResourceLabelManagerVisible() &&
      GetCurrentRom()) {
    bool visible = true;
    GetCurrentRom()->resource_label()->DisplayLabels(&visible);
    if (current_project_.project_opened() &&
        !current_project_.labels_filename.empty()) {
      current_project_.labels_filename =
          GetCurrentRom()->resource_label()->filename_;
    }
    if (!visible)
      ui_coordinator_->SetResourceLabelManagerVisible(false);
  }

  // Layout presets
  if (ui_coordinator_) {
    ui_coordinator_->DrawLayoutPresets();
  }
}

void EditorManager::ReloadProjectRegistryIfChanged() {
  PollProjectRegistryChange(/*ignore_interval=*/true);
}

void EditorManager::PollProjectRegistryChange(bool ignore_interval) {
  const auto now = std::chrono::steady_clock::now();
  if (!ignore_interval &&
      last_registry_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_registry_poll_time_ < std::chrono::seconds(2)) {
    return;
  }
  last_registry_poll_time_ = now;

  if (!current_project_.project_opened()) {
    watched_registry_dir_.clear();
    watched_registry_files_ = {};
    return;
  }

  const auto planning_dir = current_project_.ResolvePlanningDirectory();
  if (planning_dir.empty()) {
    watched_registry_dir_.clear();
    watched_registry_files_ = {};
    return;
  }

  static constexpr std::array<std::string_view, 4> kRegistryFiles = {
      "dungeons.json",
      "oracle_resource_labels.json",
      "oracle_room_labels.json",
      "story_events.json",
  };
  std::array<WatchedRegistryFile, 4> current_files{};
  for (size_t i = 0; i < kRegistryFiles.size(); ++i) {
    const auto file_path = planning_dir / kRegistryFiles[i];
    std::error_code ec;
    const bool exists = std::filesystem::exists(file_path, ec);
    if (ec || !exists) {
      continue;
    }
    current_files[i].exists = true;
    current_files[i].size = std::filesystem::file_size(file_path, ec);
    if (ec) {
      current_files[i].size = 0;
    }
    current_files[i].mtime = std::filesystem::last_write_time(file_path, ec);
    if (ec) {
      current_files[i].mtime = {};
    }
  }

  const std::string dir_str = planning_dir.string();
  if (dir_str == watched_registry_dir_ &&
      current_files == watched_registry_files_) {
    return;
  }

  watched_registry_dir_ = dir_str;
  watched_registry_files_ = current_files;

  if (!current_project_.ReloadProjectRegistry()) {
    return;
  }

  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      if (session->project_context.has_value() &&
          IsCurrentProjectContextOwnedBySession(session->session_id())) {
        session->project_context->hack_manifest =
            current_project_.hack_manifest;
        session->project_context->resource_labels =
            current_project_.resource_labels;
      }
    }
  }

  in_registry_poll_ = true;
  RefreshResourceLabelProvider();
  in_registry_poll_ = false;
}

void EditorManager::PollCanvasAnnotationsChange() {
  const auto now = std::chrono::steady_clock::now();
  if (last_annotations_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_annotations_poll_time_ < std::chrono::seconds(2)) {
    return;
  }
  last_annotations_poll_time_ = now;
  if (!current_project_.project_opened()) {
    return;
  }
  if (auto* store = GetAnnotationStore(&current_project_)) {
    (void)store->ReloadIfChanged();
  }
}

void EditorManager::RunEmulator() {
  auto* current_rom = GetCurrentRom();
  if (!current_rom)
    return;

  // Visible emulator: lazy-init + render + tick via Run(rom).
  // Hidden emulator: pause by default so switching editors does not keep game
  // audio/frame state advancing. Opt-in background keep-alive is a user pref.
  // MusicPlayer drives its own RunAudioFrame path when needed.
  if (ui_coordinator_ && ui_coordinator_->IsEmulatorVisible()) {
    emulator_.Run(current_rom);
    return;
  }

  if (!emulator_.running() || !emulator_.is_snes_initialized()) {
    return;
  }
  if (!ShouldTickEmulatorWhenHidden(
          user_settings_.prefs().emulator_keep_running_in_background)) {
    return;
  }

  if (emulator_.is_audio_focus_mode()) {
    emulator_.RunAudioFrame();
  } else {
    emulator_.RunFrameOnly();
  }
}

void EditorManager::DrawUiAreaAnnotatorOverlay() {
  if (ImGui::GetCurrentContext() == nullptr ||
      !ImGui::GetCurrentContext()->WithinFrameScope) {
    return;
  }

  UiAnnotatorContext ctx;
  const size_t session_id = GetCurrentSessionId();
  ctx.session_id = session_id;
  ctx.active_category = window_manager_.GetActiveCategory();
  if (current_editor_) {
    ctx.active_editor =
        EditorRegistry::GetEditorCategory(current_editor_->type());
    if (current_editor_->type() == EditorType::kDungeon) {
      if (const auto* dungeon =
              static_cast<const DungeonEditorV2*>(current_editor_)) {
        if (dungeon->current_room_id() >= 0) {
          ctx.detail_context =
              absl::StrFormat("Room $%03X", dungeon->current_room_id());
        }
      }
    } else if (current_editor_->type() == EditorType::kOverworld) {
      if (const auto* ow =
              static_cast<const OverworldEditor*>(current_editor_)) {
        ctx.detail_context = absl::StrFormat("Map $%02X", ow->current_map_id());
      }
    }
  } else {
    ctx.active_editor = ctx.active_category;
  }

  if (current_project_.project_opened()) {
    ctx.project_path = current_project_.filepath;
    const auto bundle_root =
        project::YazeProject::ResolveBundleRoot(current_project_.filepath);
    const std::filesystem::path base_dir =
        bundle_root.empty()
            ? std::filesystem::path(current_project_.filepath).parent_path()
            : std::filesystem::path(bundle_root);
    if (!base_dir.empty()) {
      ctx.output_dir = base_dir / "proposals" / "ui_feedback";
    }
  }
  if (const auto* rom = GetCurrentRom()) {
    ctx.rom_path = rom->filename();
  }

  ctx.resolve_panel_display_name =
      [this, session_id](std::string_view panel_id) -> std::string {
    if (panel_id.empty()) {
      return {};
    }
    if (const auto* desc = window_manager_.GetWindowDescriptor(
            session_id, std::string(panel_id))) {
      return desc->display_name;
    }
    return {};
  };
  ctx.notify_toast = [this](const std::string& msg) {
    toast_manager_.Show(msg, ToastType::kInfo);
  };

  ui_area_annotator_.DrawOverlay(ctx);
}

}  // namespace editor
}  // namespace yaze
