// Related header
#include "editor_manager.h"
#include "app/editor/music/music_editor.h"
#include "app/editor/shell/windows/proposal_document.h"
#include "app/editor/shell/windows/proposal_inbox_panel.h"
#include "core/actor_proposal.h"

// C system headers
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

// C++ standard library headers
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

// Third-party library headers
#define IMGUI_DEFINE_MATH_OPERATORS
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "imgui/imgui.h"
#ifdef YAZE_WITH_JSON
#include "nlohmann/json.hpp"
#endif
#ifdef _WIN32
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

// Project headers
#include "app/application.h"
#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/screen_editor.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/hack/workflow/hack_workflow_backend_factory.h"
#include "app/editor/hack/workflow/project_workflow_output_panel.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/activity_bar.h"
#include "app/editor/menu/menu_orchestrator.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/windows/dashboard_panel.h"
#include "app/editor/shell/windows/project_management_panel.h"
#include "app/editor/shell/windows/settings_panel.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/emulator_runtime_policy.h"
#include "app/editor/system/project_workflow_status.h"
#include "app/editor/system/session/collision_source_pairing.h"
#include "app/editor/system/session/default_editor_factories.h"
#include "app/editor/system/shortcut_configurator.h"
#include "app/editor/system/workspace/panel_visibility.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/emu/emulator.h"
#include "app/emu/i_emulator.h"
#include "app/gfx/debug/performance/performance_dashboard.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/platform/font_loader.h"
#include "app/platform/ios/ios_platform_state.h"
#include "app/platform/timing.h"
#include "app/testing/test_manager.h"
#include "core/custom_gfx_manifest.h"
#include "core/custom_gfx_wall_kit.h"
#include "core/features.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/native_save_receipt.h"
#include "core/palette_catalog.h"
#include "core/project.h"
#include "core/project_workspace.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "editor/core/content_registry.h"
#include "editor/core/editor_context.h"
#include "editor/events/core_events.h"
#include "editor/layout/layout_coordinator.h"
#include "editor/menu/right_drawer_manager.h"
#include "editor/system/editor_activator.h"
#include "editor/system/shortcut_manager.h"
#include "editor/ui/rom_load_options_dialog.h"
#include "rom/rom.h"
#include "rom/rom_diff.h"
#include "rom/transaction.h"
#include "startup_flags.h"
#include "util/file_util.h"
#include "util/i18n/language_manager.h"
#include "util/log.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "yaze_config.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/oracle_rom_safety_preflight.h"
#include "zelda3/dungeon/water_fill_zone.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/resource_labels.h"
#include "zelda3/screen/dungeon_map.h"
#include "zelda3/sprite/sprite.h"

// Conditional platform headers
#ifdef __EMSCRIPTEN__
#include "app/platform/wasm/wasm_control_api.h"
#include "app/platform/wasm/wasm_loading_manager.h"
#include "app/platform/wasm/wasm_session_bridge.h"
#endif

// Conditional test headers
#ifdef YAZE_ENABLE_TESTING
#include "app/testing/core_systems_test_suite.h"
#include "app/testing/e2e_test_suite.h"
#include "app/testing/integrated_test_suite.h"
#include "app/testing/rom_dependent_test_suite.h"
#include "app/testing/zscustomoverworld_test_suite.h"
#endif
#ifdef YAZE_WITH_GRPC
#include "app/testing/z3ed_test_suite.h"
#endif

namespace yaze::editor {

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

void UpdateRunWorkflowStatus(StatusBar* status_bar,
                             ProjectManagementPanel* project_panel,
                             const ProjectWorkflowStatus& status) {
  ContentRegistry::Context::SetRunWorkflowStatus(status);
  if (status_bar != nullptr) {
    status_bar->SetRunStatus(status);
  }
  if (project_panel != nullptr) {
    project_panel->SetRunStatus(status);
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

void MergeRightDrawerWidthPreferences(
    std::unordered_map<std::string, float>* preferences,
    const std::unordered_map<std::string, float>& drawer_widths) {
  if (preferences == nullptr) {
    return;
  }
  constexpr std::array<const char*, 9> kDrawerWidthKeys = {
      "right_sidebar.shared", "agent_chat", "proposals", "settings",    "help",
      "notifications",        "properties", "project",   "tool_output",
  };
  for (const char* key : kDrawerWidthKeys) {
    preferences->erase(key);
  }
  for (const auto& [key, width] : drawer_widths) {
    preferences->insert_or_assign(key, width);
  }
}

std::string StripSessionPrefix(absl::string_view panel_id) {
  if (panel_id.size() > 2 && panel_id[0] == 's' &&
      absl::ascii_isdigit(panel_id[1])) {
    const size_t dot = panel_id.find('.');
    if (dot != absl::string_view::npos) {
      return std::string(panel_id.substr(dot + 1));
    }
  }
  return std::string(panel_id);
}

void SeedOracleProjectInRecents() {
  namespace fs = std::filesystem;

  // An explicit app-data root belongs to an isolated caller; its recent list
  // must not pick up projects from the developer's checkout.
  if (const char* app_data = std::getenv("YAZE_APP_DATA_DIR");
      app_data != nullptr && *app_data != '\0') {
    return;
  }

  // Seed a new profile once. An existing history belongs to the user.
  auto& manager = project::RecentFilesManager::GetInstance();
  if (!manager.GetRecentFiles().empty()) {
    return;
  }

  std::vector<fs::path> roots;
  if (const char* home = std::getenv("HOME");
      home != nullptr && std::strlen(home) > 0) {
    roots.push_back(fs::path(home) / "src" / "hobby" / "oracle-of-secrets");
  }

  std::vector<fs::path> candidates;
  std::unordered_set<std::string> seen;
  auto add_candidate = [&](const fs::path& path) {
    std::error_code ec;
    std::string ext = path.extension().string();
    absl::AsciiStrToLower(&ext);
    if (ext != ".yaze" && ext != ".yazeproj") {
      return;
    }
    if (!fs::exists(path, ec) || ec) {
      return;
    }
    const std::string normalized = fs::weakly_canonical(path, ec).string();
    const std::string key = normalized.empty() ? path.string() : normalized;
    if (key.empty() || seen.count(key) > 0) {
      return;
    }
    seen.insert(key);
    candidates.push_back(path);
  };

  for (const auto& root : roots) {
    std::error_code ec;
    if (!fs::exists(root, ec) || ec) {
      continue;
    }

    // Priority candidates first.
    add_candidate(root / "Oracle-of-Secrets.yaze");
    add_candidate(root / "Oracle of Secrets.yaze");
    add_candidate(root / "Oracle-of-Secrets.yazeproj");
    add_candidate(root / "Oracle of Secrets.yazeproj");
    add_candidate(root / "Roms" / "Oracle of Secrets.yaze");

    // Also detect additional local project files nearby.
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    if (ec) {
      continue;
    }
    for (; it != end; it.increment(ec)) {
      if (ec) {
        ec.clear();
        continue;
      }
      if (it.depth() >= 2) {
        it.disable_recursion_pending();
      }
      add_candidate(it->path());
    }
  }

  if (candidates.empty()) {
    return;
  }

  // Add in reverse so the first candidate remains most recent.
  for (auto it = candidates.rbegin(); it != candidates.rend(); ++it) {
    manager.AddFile(it->string());
  }
  manager.Save();
}

}  // namespace

std::optional<EditorType> ParseEditorTypeFromString(absl::string_view name) {
  std::string normalized = std::string(name);
  absl::StripAsciiWhitespace(&normalized);
  const std::string lower = absl::AsciiStrToLower(normalized);
  for (int i = 0; i < static_cast<int>(kEditorTypeCount); ++i) {
    const auto type = static_cast<EditorType>(i);
    const std::string name_candidate =
        absl::AsciiStrToLower(EditorRegistry::GetEditorName(type));
    const std::string category_candidate =
        absl::AsciiStrToLower(EditorRegistry::GetEditorCategory(type));
    if (name_candidate == lower || category_candidate == lower) {
      return type;
    }
  }
  return std::nullopt;
}

// Static registry of editors that use the card-based layout system
// These editors register their cards with WorkspaceWindowManager and manage their
// own windows They do NOT need the traditional ImGui::Begin/End wrapper - they
// create cards internally
bool EditorManager::IsPanelBasedEditor(EditorType type) {
  return EditorRegistry::IsPanelBasedEditor(type);
}

void EditorManager::ResetWorkspaceLayout() {
  layout_coordinator_.ResetWorkspaceLayout();
}

void EditorManager::ApplyLayoutPreset(const std::string& preset_name) {
  // Writer's windows belong to the Message editor. Activate it first and apply
  // the preset after the switch, or its windows would open in a hidden
  // category.
  if (preset_name == "Writer" &&
      window_manager_.GetActiveCategory() != "Message") {
    SwitchToEditor(EditorType::kMessage, /*force_visible=*/true);
    QueueDeferredAction(
        [this, preset_name, session_id = GetCurrentSessionId()] {
          if (GetCurrentSessionId() == session_id &&
              window_manager_.GetActiveCategory() == "Message") {
            layout_coordinator_.ApplyLayoutPreset(preset_name, session_id);
          }
        });
    return;
  }
  layout_coordinator_.ApplyLayoutPreset(preset_name, GetCurrentSessionId());
}

bool EditorManager::ApplyLayoutProfile(const std::string& profile_id) {
  if (!layout_manager_) {
    return false;
  }

  const size_t session_id = GetCurrentSessionId();
  const EditorType current_type =
      current_editor_ ? current_editor_->type() : EditorType::kUnknown;

  LayoutProfile applied_profile;
  if (!layout_manager_->ApplyBuiltInProfile(profile_id, session_id,
                                            current_type, &applied_profile)) {
    return false;
  }

  if (applied_profile.open_agent_chat && right_drawer_manager_) {
    right_drawer_manager_->OpenDrawer(
        RightDrawerManager::DrawerType::kAgentChat);
    const float default_width = RightDrawerManager::GetDefaultDrawerWidth(
        RightDrawerManager::DrawerType::kAgentChat, current_type);
    right_drawer_manager_->SetDrawerWidth(
        RightDrawerManager::DrawerType::kAgentChat,
        std::max(default_width, 480.0f));
  }

  toast_manager_.Show(
      absl::StrFormat("Layout Profile: %s", applied_profile.label),
      ToastType::kSuccess);
  return true;
}

void EditorManager::CaptureTemporaryLayoutSnapshot() {
  if (!layout_manager_) {
    return;
  }
  layout_manager_->CaptureTemporarySessionLayout(GetCurrentSessionId());
  toast_manager_.Show("Captured temporary layout snapshot", ToastType::kInfo);
}

void EditorManager::RestoreTemporaryLayoutSnapshot(bool clear_after_restore) {
  if (!layout_manager_) {
    return;
  }

  if (layout_manager_->RestoreTemporarySessionLayout(GetCurrentSessionId(),
                                                     clear_after_restore)) {
    toast_manager_.Show("Restored temporary layout snapshot",
                        ToastType::kSuccess);
  } else {
    toast_manager_.Show("No temporary layout snapshot available",
                        ToastType::kWarning);
  }
}

void EditorManager::ClearTemporaryLayoutSnapshot() {
  if (!layout_manager_) {
    return;
  }
  layout_manager_->ClearTemporarySessionLayout();
  toast_manager_.Show("Cleared temporary layout snapshot", ToastType::kInfo);
}

bool EditorManager::SaveLayoutSnapshotAs(const std::string& name) {
  if (!layout_manager_)
    return false;
  if (name.empty()) {
    toast_manager_.Show("Snapshot name cannot be empty", ToastType::kWarning);
    return false;
  }
  const bool ok =
      layout_manager_->SaveNamedSnapshot(name, GetCurrentSessionId());
  if (ok) {
    toast_manager_.Show(absl::StrFormat("Saved snapshot '%s'", name),
                        ToastType::kSuccess);
  } else {
    toast_manager_.Show(absl::StrFormat("Failed to save snapshot '%s'", name),
                        ToastType::kError);
  }
  return ok;
}

bool EditorManager::RestoreLayoutSnapshot(const std::string& name,
                                          bool remove_after_restore) {
  if (!layout_manager_)
    return false;
  const bool ok = layout_manager_->RestoreNamedSnapshot(
      name, GetCurrentSessionId(), remove_after_restore);
  if (ok) {
    toast_manager_.Show(absl::StrFormat("Restored snapshot '%s'", name),
                        ToastType::kSuccess);
  } else {
    toast_manager_.Show(absl::StrFormat("Snapshot '%s' not available", name),
                        ToastType::kWarning);
  }
  return ok;
}

bool EditorManager::DeleteLayoutSnapshot(const std::string& name) {
  if (!layout_manager_)
    return false;
  const bool ok = layout_manager_->DeleteNamedSnapshot(name);
  if (ok) {
    toast_manager_.Show(absl::StrFormat("Deleted snapshot '%s'", name),
                        ToastType::kInfo);
  }
  return ok;
}

std::vector<std::string> EditorManager::ListLayoutSnapshots() const {
  if (!layout_manager_)
    return {};
  return layout_manager_->ListNamedSnapshots(GetCurrentSessionId());
}

void EditorManager::SyncLayoutScopeFromCurrentProject() {
  if (!layout_manager_) {
    return;
  }

  if (current_project_.project_opened()) {
    layout_manager_->SetProjectLayoutKey(
        current_project_.MakeStorageKey("layouts"));
  } else {
    layout_manager_->UseGlobalLayouts();
  }
}

bool EditorManager::HasPreviousEditorLayout() const {
  return current_editor_ &&
         layout_coordinator_.HasPreviousEditorLayout(current_editor_->type());
}

void EditorManager::RestorePreviousEditorLayout() {
  if (current_editor_) {
    layout_coordinator_.RestorePreviousEditorLayout(current_editor_->type());
  }
}

void EditorManager::ResetCurrentEditorLayout() {
  if (!current_editor_) {
    toast_manager_.Show("No active editor to reset", ToastType::kWarning);
    return;
  }
  // Choosing defaults ends automatic reapplication of a named layout. Keep
  // the named layout itself; the recovery snapshot also retains live docking.
  user_settings_.prefs().last_applied_layout_name.clear();
  settings_dirty_ = true;
  settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
  layout_coordinator_.ResetCurrentEditorLayout(current_editor_->type(),
                                               GetCurrentSessionId());
}

#ifdef YAZE_BUILD_AGENT_UI
void EditorManager::ShowAIAgent() {
  if (EditorRegistry::ShouldWarnAboutExperimentalEditor(
          EditorType::kAgent,
          user_settings_.prefs().show_experimental_editors)) {
    toast_manager_.Show(
        "AI Agent is experimental. It remains available; enable experimental "
        "features in Settings to acknowledge this warning.",
        ToastType::kWarning);
  }
  // Apply saved agent settings from the current project when opening the Agent
  // UI to respect the user's preferred provider/model.
  // TODO: Implement LoadAgentSettingsFromProject in AgentChat or AgentEditor
  agent_ui_->ShowAgent();
  window_manager_.SetActiveCategory("Agent");
  layout_coordinator_.InitializeEditorLayout(EditorType::kAgent);
  for (const auto& window_id :
       LayoutPresets::GetDefaultWindows(EditorType::kAgent)) {
    window_manager_.OpenWindow(window_id);
  }
}

void EditorManager::ShowChatHistory() {
  agent_ui_->ShowChatHistory();
}

AgentEditor* EditorManager::GetAgentEditor() {
  return agent_ui_->GetAgentEditor();
}
#endif

EditorManager::EditorManager()
    : agent_ui_(std::make_unique<AgentUiController>()),
      project_manager_(&toast_manager_),
      rom_file_manager_(&toast_manager_) {
  std::stringstream ss;
  ss << YAZE_VERSION_MAJOR << "." << YAZE_VERSION_MINOR << "."
     << YAZE_VERSION_PATCH;
  ss >> version_;

  // Initialize Core Context
  editor_context_ = std::make_unique<GlobalEditorContext>(event_bus_);
  ContentRegistry::Context::SetGlobalContext(editor_context_.get());
  status_bar_.Initialize(editor_context_.get());

  InitializeSubsystems();
  RegisterEditors();
  SubscribeToEvents();

  // STEP 5: ShortcutConfigurator created later in Initialize() method
  // It depends on all above coordinators being available
}

void EditorManager::InitializeSubsystems() {
  RefreshHackWorkflowBackend();

  // STEP 1: Initialize PopupManager FIRST
  popup_manager_ = std::make_unique<PopupManager>(this);
  popup_manager_->Initialize();  // Registers all popups with PopupID constants

  // STEP 2: Initialize SessionCoordinator (independent of popups)
  session_coordinator_ = std::make_unique<SessionCoordinator>(
      &window_manager_, &toast_manager_, &user_settings_);
  session_coordinator_->SetEditorRegistry(&editor_registry_);

  // STEP 3: Initialize MenuOrchestrator (depends on popup_manager_,
  // session_coordinator_)
  menu_orchestrator_ = std::make_unique<MenuOrchestrator>(
      this, menu_builder_, rom_file_manager_, project_manager_,
      editor_registry_, *session_coordinator_, toast_manager_, *popup_manager_);

  // Wire up the window manager for the View menu window listing
  menu_orchestrator_->SetWindowManager(&window_manager_);
  menu_orchestrator_->SetStatusBar(&status_bar_);
  menu_orchestrator_->SetUserSettings(&user_settings_);
  menu_orchestrator_->SetShortcutManager(&shortcut_manager_);

  session_coordinator_->SetEditorManager(this);
  session_coordinator_->SetBeforeSessionTransition(
      [this] { return RetireNativeSaveTransfer("rebound"); });
  session_coordinator_->SetEventBus(&event_bus_);  // Enable event publishing
  ContentRegistry::Context::SetEventBus(
      &event_bus_);  // Global event bus access

  // Expose UserSettings to cross-editor panels that don't get constructor
  // injection (e.g. Layout Designer, which reads named_layouts). The
  // LayoutManager setter happens below once the unique_ptr is constructed.
  ContentRegistry::Context::SetUserSettings(&user_settings_);
  ContentRegistry::Context::SetToastManager(&toast_manager_);

  // STEP 3.5: Initialize RomLifecycleManager (depends on popup_manager_,
  // session_coordinator_, rom_file_manager_, toast_manager_)
  rom_lifecycle_.Initialize({
      .rom_file_manager = &rom_file_manager_,
      .session_coordinator = session_coordinator_.get(),
      .toast_manager = &toast_manager_,
      .popup_manager = popup_manager_.get(),
      .project = &current_project_,
  });
  project_manager_.SetBuildWorkflowServices(&rom_lifecycle_);

  // STEP 4: Initialize UICoordinator (depends on popup_manager_,
  // session_coordinator_, window_manager_)
  ui_coordinator_ = std::make_unique<UICoordinator>(
      this, rom_file_manager_, project_manager_, editor_registry_,
      window_manager_, *session_coordinator_, window_delegate_, toast_manager_,
      *popup_manager_, shortcut_manager_);

  // STEP 4.5: Initialize LayoutManager (DockBuilder layouts for editors)
  layout_manager_ = std::make_unique<LayoutManager>();
  layout_manager_->SetWindowManager(&window_manager_);
  window_manager_.set_pre_panel_draw_hook([this]() {
    if (layout_manager_) {
      layout_manager_->FlushPendingPanelOpenDocks();
    }
  });
  layout_manager_->UseGlobalLayouts();
  // Expose to cross-editor panels that drive the live dockspace (Layout
  // Designer). Must land after the unique_ptr is constructed.
  ContentRegistry::Context::SetLayoutManager(layout_manager_.get());
  workspace_manager_.set_layout_manager(layout_manager_.get());
  workspace_manager_.set_apply_preset_callback(
      [this](const std::string& preset_name) {
        ApplyLayoutPreset(preset_name);
      });
  window_delegate_.set_apply_preset_callback(
      [this](const std::string& preset_name) {
        ApplyLayoutPreset(preset_name);
      });

  // STEP 4.6: Initialize RightDrawerManager (right-side sliding drawers)
  right_drawer_manager_ = std::make_unique<RightDrawerManager>();
  right_drawer_manager_->SetToastManager(&toast_manager_);
  right_drawer_manager_->SetProposalDrawer(&proposal_drawer_);
  proposal_drawer_.SetOpenProposalInboxCallback(
      [this]() { OpenProposalInbox(); });
  right_drawer_manager_->SetPropertiesPanel(&selection_properties_panel_);
  right_drawer_manager_->SetShortcutManager(&shortcut_manager_);
  right_drawer_manager_->SetSettingsPanelProvider([this]() -> SettingsPanel* {
    // The drawers button and the palette toggle open the Settings drawer
    // directly; on the Welcome screen there is no session yet. Create an
    // empty one, as SwitchToEditor does for ROM-less editors (BUG-020).
    if (session_coordinator_ && GetCurrentEditorSet() == nullptr) {
      session_coordinator_->CreateNewSession();
    }
    auto* editor_set = GetCurrentEditorSet();
    return editor_set ? editor_set->GetSettingsPanel() : nullptr;
  });
  selection_properties_panel_.SetAgentCallbacks(
      [](const std::string&) {},
      [this]() {
        if (right_drawer_manager_) {
          right_drawer_manager_->OpenDrawer(
              RightDrawerManager::DrawerType::kProposals);
        }
      });
  status_bar_.SetAgentToggleCallback([this]() {
    if (right_drawer_manager_) {
      right_drawer_manager_->ToggleDrawer(
          RightDrawerManager::DrawerType::kAgentChat);
    } else {
      agent_ui_->ShowAgent();
    }
  });

  // Initialize ProjectManagementPanel for project/version management
  project_management_panel_ = std::make_unique<ProjectManagementPanel>();
  project_management_panel_->SetToastManager(&toast_manager_);
  project_file_editor_.SetSaveGuardCallback(
      [this](const std::string& filepath, const std::string& contents) {
        return PrepareRawProjectFileSave(filepath, contents);
      });
  project_file_editor_.SetSaveCompleteCallback(
      [this](const std::string& filepath, const std::string& contents) {
        return CommitRawProjectFileSave(filepath, contents);
      });
  window_manager_.RegisterWindowContent(
      std::make_unique<workflow::ProjectWorkflowOutputPanel>());
  InitializeProposalWorkspace();
  project_management_panel_->SetSwapRomCallback([this]() {
    // Prompt user to select a new ROM for the project
    auto rom_path = util::FileDialogWrapper::ShowOpenFileDialog(
        util::MakeRomFileDialogOptions(false));
    if (!rom_path.empty()) {
      auto status = SwapProjectRom(rom_path);
      if (status.ok()) {
        toast_manager_.Show("Project ROM updated and reloaded.",
                            ToastType::kSuccess);
      } else {
        toast_manager_.Show(absl::StrFormat("Failed to update project ROM: %s",
                                            status.message()),
                            ToastType::kError);
      }
    }
  });
  project_management_panel_->SetReloadRomCallback([this]() {
    if (current_project_.project_opened() &&
        !current_project_.rom_filename.empty()) {
      auto status = ReloadProjectRom();
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to reload ROM: %s", status.message()),
            ToastType::kError);
      }
    }
  });
  project_management_panel_->SetSaveProjectCallback([this]() {
    auto status = SaveProject();
    if (status.ok()) {
      toast_manager_.Show("Project saved", ToastType::kSuccess);
    } else if (!(popup_manager_ && popup_manager_->IsVisible(
                                       PopupID::kProjectDescriptorChanged))) {
      toast_manager_.Show(
          absl::StrFormat("Failed to save project: %s", status.message()),
          ToastType::kError);
    }
    return status;
  });
  project_management_panel_->SetBrowseFolderCallback(
      [this](const std::string& type) {
        auto folder_path = util::FileDialogWrapper::ShowOpenFolderDialog();
        if (!folder_path.empty()) {
          if (type == "code") {
            current_project_.code_folder = folder_path;
            // Update assembly editor path
            if (auto* editor_set = GetCurrentEditorSet()) {
// iOS: avoid blocking folder enumeration on the UI thread.
#if !(defined(__APPLE__) && TARGET_OS_IOS == 1)
              editor_set->OpenAssemblyFolder(folder_path);
#endif
              window_manager_.SetFileBrowserPath("Assembly", folder_path);
            }
          } else if (type == "assets") {
            current_project_.assets_folder = folder_path;
          }
          MarkCurrentProjectDirty();
          if (project_management_panel_) {
            project_management_panel_->SetProject(&current_project_, true);
          }
          toast_manager_.Show(absl::StrFormat("%s folder set: %s", type.c_str(),
                                              folder_path.c_str()),
                              ToastType::kSuccess);
        }
      });
  project_management_panel_->SetBuildProjectCallback(
      [this]() { QueueBuildCurrentProject(); });
  project_management_panel_->SetCancelBuildCallback(
      [this]() { CancelQueuedProjectBuild(); });
  project_management_panel_->SetRunProjectCallback(
      [this]() { (void)RunCurrentProject(); });
  ContentRegistry::Context::SetStartBuildWorkflowCallback(
      [this]() { QueueBuildCurrentProject(); });
  ContentRegistry::Context::SetRunProjectWorkflowCallback(
      [this]() { (void)RunCurrentProject(); });
  ContentRegistry::Context::SetShowWorkflowOutputCallback([this]() {
    window_manager_.OpenWindow("workflow.output");
    window_manager_.MarkWindowRecentlyUsed("workflow.output");
  });
  ContentRegistry::Context::SetCancelBuildWorkflowCallback(
      [this]() { CancelQueuedProjectBuild(); });
  right_drawer_manager_->SetProjectManagementPanel(
      project_management_panel_.get());

  // STEP 4.6.1: Initialize LayoutCoordinator (facade for layout operations)
  LayoutCoordinator::Dependencies layout_deps;
  layout_deps.layout_manager = layout_manager_.get();
  layout_deps.window_manager = &window_manager_;
  layout_deps.ui_coordinator = ui_coordinator_.get();
  layout_deps.toast_manager = &toast_manager_;
  layout_deps.status_bar = &status_bar_;
  layout_deps.right_drawer_manager = right_drawer_manager_.get();
  layout_coordinator_.Initialize(layout_deps);

  // STEP 4.6.2: Initialize EditorActivator (editor switching and jump navigation)
  EditorActivator::Dependencies activator_deps;
  activator_deps.window_manager = &window_manager_;
  activator_deps.layout_manager = layout_manager_.get();
  activator_deps.ui_coordinator = ui_coordinator_.get();
  activator_deps.right_drawer_manager = right_drawer_manager_.get();
  activator_deps.toast_manager = &toast_manager_;
  activator_deps.event_bus = &event_bus_;
  activator_deps.ensure_editor_assets_loaded = [this](EditorType type) {
    return EnsureEditorAssetsLoaded(type);
  };
  activator_deps.get_current_editor_set = [this]() {
    return GetCurrentEditorSet();
  };
  activator_deps.get_current_session_id = [this]() {
    return GetCurrentSessionId();
  };
  activator_deps.queue_deferred_action = [this](std::function<void()> action) {
    QueueDeferredAction(std::move(action));
  };
  editor_activator_.Initialize(activator_deps);

  // STEP 4.7: Initialize ActivityBar
  activity_bar_ = std::make_unique<ActivityBar>(
      window_manager_,
      [this]() -> bool {
        if (auto* editor_set = GetCurrentEditorSet()) {
          if (auto* dungeon_editor = editor_set->GetEditorAs<DungeonEditorV2>(
                  EditorType::kDungeon)) {
            return dungeon_editor->IsWorkbenchWorkflowEnabled();
          }
        }
        return false;
      },
      [this](bool enabled) {
        if (auto* editor_set = GetCurrentEditorSet()) {
          if (auto* dungeon_editor = editor_set->GetEditorAs<DungeonEditorV2>(
                  EditorType::kDungeon)) {
            dungeon_editor->QueueWorkbenchWorkflowMode(enabled);
          }
        }
      },
      [this](const std::string& category) {
        return GetEditorContextSnapshot(category);
      });

  // Wire per-user sidebar prefs so right-click / drag mutate persisted state.
  activity_bar_->SetUserSettings(&user_settings_);

  // Populate the MoreActions registry with the default rail entries. External
  // callers can Register/Unregister further entries at runtime.
  auto& registry = activity_bar_->actions_registry();
  registry.Register({"command_palette",
                     "Command Palette",
                     ICON_MD_TERMINAL,
                     [this]() { window_manager_.TriggerShowCommandPalette(); },
                     {}});
  registry.Register({"keyboard_shortcuts",
                     "Keyboard Shortcuts",
                     ICON_MD_KEYBOARD,
                     [this]() { window_manager_.TriggerShowShortcuts(); },
                     {}});
  registry.Register({"open_rom_project",
                     "Open ROM / Project",
                     ICON_MD_FOLDER_OPEN,
                     [this]() { window_manager_.TriggerOpenRom(); },
                     {}});
  registry.Register({"settings",
                     "Settings",
                     ICON_MD_SETTINGS,
                     [this]() { window_manager_.TriggerShowSettings(); },
                     {}});

  // WindowHost is the declarative window registration surface used by
  // editor/runtime systems.
  window_host_ = std::make_unique<WindowHost>(&window_manager_);

  // Wire up EventBus to WorkspaceWindowManager for action event publishing
  window_manager_.SetEventBus(&event_bus_);
}

void EditorManager::RegisterEditors() {
  // Auto-register panels from ContentRegistry (Unified Panel System)
  auto registry_panels = ContentRegistry::Panels::CreateAll();
  for (auto& panel : registry_panels) {
    window_manager_.RegisterRegistryWindowContent(std::move(panel));
  }

  // STEP 4.8: Initialize DashboardPanel
  dashboard_panel_ = std::make_unique<DashboardPanel>(this);

  if (window_host_) {
    WindowDefinition dashboard_definition;
    dashboard_definition.id = "dashboard.main";
    dashboard_definition.display_name = "Dashboard";
    dashboard_definition.icon = ICON_MD_DASHBOARD;
    dashboard_definition.category = "Dashboard";
    dashboard_definition.window_title = " Dashboard";
    dashboard_definition.shortcut_hint = "Ctrl+E";
    dashboard_definition.priority = 0;
    dashboard_definition.visibility_flag = dashboard_panel_->visibility_flag();
    dashboard_definition.presentation =
        WindowPresentationPolicy::CoreWorkspace();
    window_host_->RegisterWindow(dashboard_definition);
  } else {
    window_manager_.RegisterWindow(
        {.card_id = "dashboard.main",
         .display_name = "Dashboard",
         .window_title = " Dashboard",
         .icon = ICON_MD_DASHBOARD,
         .category = "Dashboard",
         .presentation = WindowPresentationPolicy::CoreWorkspace(),
         .shortcut_hint = "Ctrl+E",
         .visibility_flag = dashboard_panel_->visibility_flag(),
         .priority = 0});
  }
}

void EditorManager::SubscribeToEvents() {
  // Subscribe to session lifecycle events via EventBus
  // (replaces SessionObserver pattern)
  event_bus_.Subscribe<SessionSwitchedEvent>(
      [this](const SessionSwitchedEvent& e) {
        HandleSessionSwitched(e.new_index, e.session, e.transient);
      });

  event_bus_.Subscribe<SessionCreatedEvent>(
      [this](const SessionCreatedEvent& e) {
        HandleSessionCreated(e.index, e.session);
      });

  event_bus_.Subscribe<SessionClosedEvent>(
      [this](const SessionClosedEvent& e) { HandleSessionClosed(e.index); });

  event_bus_.Subscribe<RomLoadedEvent>([this](const RomLoadedEvent& e) {
    HandleSessionRomLoaded(e.session_id, e.rom);
  });

  // Subscribe to FrameGuiBeginEvent for ImGui-safe deferred action processing
  // This replaces scattered manual processing calls with event-driven execution
  event_bus_.Subscribe<FrameGuiBeginEvent>([this](const FrameGuiBeginEvent&) {
    ui_sync_frame_id_.fetch_add(1, std::memory_order_relaxed);

    // Process LayoutCoordinator's deferred actions
    layout_coordinator_.ProcessDeferredActions();

    // Process EditorManager's deferred actions
    if (!deferred_actions_.empty()) {
      std::vector<std::function<void()>> actions_to_execute;
      actions_to_execute.swap(deferred_actions_);
      const int processed_count = static_cast<int>(actions_to_execute.size());
      for (auto& action : actions_to_execute) {
        action();
      }
      if (processed_count > 0) {
        const int remaining = pending_editor_deferred_actions_.fetch_sub(
                                  processed_count, std::memory_order_relaxed) -
                              processed_count;
        if (remaining < 0) {
          pending_editor_deferred_actions_.store(0, std::memory_order_relaxed);
        }
      }
    }
  });

  // Subscribe to UIActionRequestEvent for activity bar actions
  // This replaces direct callbacks from WorkspaceWindowManager
  event_bus_.Subscribe<UIActionRequestEvent>(
      [this](const UIActionRequestEvent& e) {
        HandleUIActionRequest(e.action);
      });

  event_bus_.Subscribe<AgentPromptSeedRequestEvent>(
      [this](const AgentPromptSeedRequestEvent& e) {
        if (agent_ui_) {
          agent_ui_->SeedRunnerPrompt(e.title, e.context, e.prompt,
                                      e.open_drawer);
        }
      });

  event_bus_.Subscribe<PanelVisibilityChangedEvent>(
      [this](const PanelVisibilityChangedEvent& e) {
        if (e.category.empty() ||
            e.category == WorkspaceWindowManager::kDashboardCategory) {
          return;
        }
        if (IsTransientPanelVisibilityId(e.base_panel_id)) {
          return;
        }
        if (e.visible && layout_manager_) {
          layout_manager_->DockPresetPositionOnPanelOpen(e.session_id,
                                                         e.base_panel_id);
        }
        auto& prefs = user_settings_.prefs();
        prefs.panel_visibility_state[e.category][e.base_panel_id] = e.visible;
        settings_dirty_ = true;
        settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
      });
}

EditorManager::~EditorManager() {
  // ContentRegistry::Context holds non-owning pointers into our members
  // (event_bus_, editor_context_, user_settings_, layout_manager_, callbacks).
  // Clear them before our members destruct so widgets that read the singleton
  // (e.g. Canvas::set_global_scale via Context::event_bus()) don't see
  // dangling pointers in tests that instantiate multiple EditorManagers.
  // Clear() resets fallback state but intentionally keeps global_context for
  // session-close semantics, so null it explicitly here.
  ContentRegistry::Context::Clear();
  ContentRegistry::Context::SetGlobalContext(nullptr);

  // GetResourceLabels() is a process-wide singleton. RefreshResourceLabelProvider
  // hands it a pointer to current_project_.hack_manifest, which dangles after
  // we destruct. Clear before our members go out of scope.
  zelda3::GetResourceLabels().SetHackManifest(nullptr);
  zelda3::GetResourceLabels().SetProjectLabels(nullptr);

  // ThemeManager is a singleton that outlives us. Clear the theme-changed
  // callback so it stops calling back into a destroyed EditorManager via the
  // captured `this` pointer. Matters for unit tests that construct and destroy
  // multiple EditorManager instances in the same process.
  gui::ThemeManager::Get().SetOnThemeChangedCallback(nullptr);
  i18n::LanguageManager::Get().SetOnLanguageChangedCallback(nullptr);

  // EventBus subscriptions are automatically cleaned up when event_bus_ is
  // destroyed (owned by this class). No manual unsubscription needed.
}

// ============================================================================
// Session Event Handlers (EventBus subscribers)
// ============================================================================

void EditorManager::RefreshResourceLabelProvider() {
  auto& provider = zelda3::GetResourceLabels();
  static zelda3::ResourceLabelProvider::ProjectLabels empty_labels;
  static zelda3::ResourceLabelProvider::ProjectLabels merged_labels;

  auto merge_labels =
      [](zelda3::ResourceLabelProvider::ProjectLabels* dst,
         const zelda3::ResourceLabelProvider::ProjectLabels& src) {
        for (const auto& [type, labels] : src) {
          auto& out = (*dst)[type];
          for (const auto& [key, value] : labels) {
            out[key] = value;
          }
        }
      };

  merged_labels.clear();
  std::vector<std::string> source_parts;

  // 1) ROM-local labels as baseline for active session.
  if (auto* rom = GetCurrentRom();
      rom && rom->resource_label() && !rom->resource_label()->labels_.empty()) {
    merge_labels(&merged_labels, rom->resource_label()->labels_);
    source_parts.push_back("rom");
  }

  // 2) Project registry labels from the active hack manifest.
  if (current_project_.project_opened() &&
      current_project_.hack_manifest.HasProjectRegistry()) {
    merge_labels(
        &merged_labels,
        current_project_.hack_manifest.project_registry().all_resource_labels);
    source_parts.push_back("registry");
  }

  // 3) Explicit project labels override all other sources.
  if (current_project_.project_opened() &&
      !current_project_.resource_labels.empty()) {
    merge_labels(&merged_labels, current_project_.resource_labels);
    source_parts.push_back("project");
  }

  auto* label_source = merged_labels.empty() ? &empty_labels : &merged_labels;
  std::string source =
      source_parts.empty() ? "empty" : absl::StrJoin(source_parts, "+");

  provider.SetProjectLabels(label_source);
  provider.SetHackManifest(current_project_.project_opened() &&
                                   current_project_.hack_manifest.loaded()
                               ? &current_project_.hack_manifest
                               : nullptr);

  const bool prefer_hmagic =
      current_project_.project_opened()
          ? current_project_.workspace_settings.prefer_hmagic_names
          : user_settings_.prefs().prefer_hmagic_sprite_names;
  provider.SetPreferHMagicNames(prefer_hmagic);

  LOG_DEBUG("EditorManager",
            "ResourceLabelProvider refreshed (source=%s, project_open=%s)",
            source.c_str(),
            current_project_.project_opened() ? "true" : "false");
}

void EditorManager::CaptureRuntimeFeatureFlags() {
  if (!runtime_feature_flags_session_id_.has_value() || !session_coordinator_) {
    return;
  }

  const auto index =
      ResolveSessionIndexById(*runtime_feature_flags_session_id_);
  if (!index.has_value()) {
    runtime_feature_flags_session_id_.reset();
    return;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(*index));
  if (!session) {
    runtime_feature_flags_session_id_.reset();
    return;
  }

  session->feature_flags = core::FeatureFlags::get();
  if (session->project_context.has_value()) {
    session->project_context->feature_flags = session->feature_flags;
  }
  if (active_project_context_session_id_ == runtime_feature_flags_session_id_) {
    current_project_.feature_flags = session->feature_flags;
  }
}

void EditorManager::CaptureActiveProjectContext() {
  if (!active_project_context_session_id_.has_value() ||
      !session_coordinator_) {
    return;
  }

  CaptureActiveProjectEditingState();
  CaptureRuntimeFeatureFlags();
  const auto index =
      ResolveSessionIndexById(*active_project_context_session_id_);
  if (!index.has_value()) {
    active_project_context_session_id_.reset();
    return;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(*index));
  if (!session) {
    active_project_context_session_id_.reset();
    return;
  }

  // The singleton can temporarily belong to another session while all editor
  // windows are ticked. Only use that value when it still belongs to this
  // project owner; otherwise its session-owned copy is authoritative.
  if (runtime_feature_flags_session_id_ == active_project_context_session_id_) {
    session->feature_flags = core::FeatureFlags::get();
  }
  // These preferences are exposed through global runtime settings, but they
  // are project workspace state. Capture them before leaving the session so a
  // later SaveProject cannot copy another session's values into this project.
  current_project_.workspace_settings.font_global_scale =
      user_settings_.prefs().font_global_scale;
  current_project_.workspace_settings.autosave_enabled =
      user_settings_.prefs().autosave_enabled;
  current_project_.workspace_settings.autosave_interval_secs =
      user_settings_.prefs().autosave_interval;
  current_project_.workspace_settings.backup_on_save =
      user_settings_.prefs().backup_before_save;
  current_project_.feature_flags = session->feature_flags;
  BindProjectContextToSession(session, current_project_);
}

void EditorManager::CaptureActiveProjectEditingState() {
  if (!active_project_context_session_id_.has_value() ||
      !session_coordinator_) {
    return;
  }

  const auto index =
      ResolveSessionIndexById(*active_project_context_session_id_);
  if (!index.has_value()) {
    return;
  }
  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(*index));
  if (!session) {
    return;
  }

  if (project_management_panel_) {
    session->project_dirty = project_management_panel_->IsProjectDirty();
  }
  session->project_file_editor_state = project_file_editor_.CaptureState();
}

absl::Status EditorManager::PrepareActiveProjectEditorDraftsForSave(
    bool publish_lyra) {
  if (!session_coordinator_) {
    return absl::OkStatus();
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (session == nullptr || !session->editors.HasPendingProjectDraftChanges()) {
    return absl::OkStatus();
  }
  if (!IsCurrentProjectContextOwnedBySession(session->session_id())) {
    return absl::FailedPreconditionError(
        "Project editor drafts require their project context to be active");
  }
  return session->editors.PrepareProjectSave(publish_lyra);
}

void EditorManager::DetachActiveProjectContext() {
  CaptureActiveProjectContext();
  active_project_context_session_id_.reset();
  runtime_feature_flags_session_id_.reset();
  version_manager_ = nullptr;
  if (project_management_panel_) {
    project_management_panel_->SetVersionManager(nullptr);
  }
}

void EditorManager::RestoreProjectContextAfterFailedOpen(
    std::optional<size_t> previous_session_id) {
  pending_project_open_transition_ = false;
  pending_project_open_previous_session_id_.reset();
  if (previous_session_id.has_value() && session_coordinator_) {
    const auto index = ResolveSessionIndexById(*previous_session_id);
    if (index.has_value()) {
      auto* previous_session =
          static_cast<RomSession*>(session_coordinator_->GetSession(*index));
      if (previous_session) {
        if (session_coordinator_->GetActiveSessionIndex() != *index) {
          session_coordinator_->SwitchToSession(*index);
        } else {
          RestoreProjectContextForSession(previous_session);
        }
        return;
      }
    }
  }

  current_project_ = project::YazeProject();
  active_project_context_session_id_.reset();
  runtime_feature_flags_session_id_.reset();
  version_manager_ = nullptr;
  ApplyCurrentProjectRuntimeContext();
  project_file_editor_.ResetForProject(&current_project_);
}

absl::Status EditorManager::DiscardProvisionalSessionCreatedSince(
    size_t previous_session_count) {
  if (!session_coordinator_ ||
      session_coordinator_->GetTotalSessionCount() <= previous_session_count) {
    return absl::OkStatus();
  }
  auto* provisional_session = session_coordinator_->GetActiveRomSession();
  if (!provisional_session) {
    return absl::InternalError(
        "A provisional session was created but is not active");
  }
  return session_coordinator_->DiscardProvisionalSession(
      provisional_session->session_id());
}

bool EditorManager::ProjectFileDraftTargetsCurrentProject() const {
  if (current_project_.filepath.empty() ||
      project_file_editor_.filepath().empty()) {
    return false;
  }
  return SessionCoordinator::PathsReferToSameBackingFile(
      project_file_editor_.filepath(), current_project_.filepath);
}

absl::Status EditorManager::PrepareRawProjectFileSave(
    const std::string& filepath, const std::string& contents) {
  CaptureActiveProjectEditingState();
  const bool targets_current = !current_project_.filepath.empty() &&
                               SessionCoordinator::PathsReferToSameBackingFile(
                                   filepath, current_project_.filepath);
  if (!targets_current) {
    // Save As to a separate descriptor is the deterministic escape hatch when
    // both the structured panel and raw document have edits.
    return absl::OkStatus();
  }
  if (IsCurrentProjectDirty()) {
    return absl::FailedPreconditionError(
        "Project settings also have unsaved changes; use raw Save As to "
        "preserve this draft, then save the project settings");
  }

  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session || !session->rom.is_loaded()) {
    return absl::FailedPreconditionError(
        "No active ROM session for this project file");
  }

  project::YazeProject parsed_project;
  RETURN_IF_ERROR(parsed_project.LoadFromString(contents, filepath));
  if (!parsed_project.project_opened()) {
    return absl::InvalidArgumentError(
        "Raw project file must contain a non-empty project name");
  }
  if (parsed_project.rom_filename.empty() ||
      !(SessionCoordinator::PathsReferToSameBackingFile(
            parsed_project.rom_filename, session->filepath) ||
        SessionCoordinator::PathsReferToSameBackingFile(
            parsed_project.rom_filename, session->rom.filename()))) {
    return absl::FailedPreconditionError(
        "Raw project file cannot change the ROM backing file of a loaded "
        "session; use Project Management > Swap ROM");
  }
  return session_coordinator_->CheckBackingFileAvailable(
      parsed_project.rom_filename, session->session_id());
}

absl::Status EditorManager::CommitRawProjectFileSave(
    const std::string& filepath, const std::string& contents) {
  if (current_project_.filepath.empty() ||
      !SessionCoordinator::PathsReferToSameBackingFile(
          filepath, current_project_.filepath)) {
    return absl::OkStatus();
  }

  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::FailedPreconditionError("No active ROM session");
  }

  project::YazeProject parsed_project;
  RETURN_IF_ERROR(parsed_project.LoadFromString(contents, filepath));
  parsed_project.RefreshDescriptorBaselineFromDisk().IgnoreError();
  current_project_ = std::move(parsed_project);
  BindProjectContextToSession(session, current_project_);
  session->project_dirty = false;
  active_project_context_session_id_ = session->session_id();
  runtime_feature_flags_session_id_ = session->session_id();
  version_manager_ = session->version_manager.get();
  ApplyCurrentProjectRuntimeContext();
  if (project_management_panel_) {
    project_management_panel_->SetProject(&current_project_, false);
  }
  return absl::OkStatus();
}

void EditorManager::RebaseCleanProjectFileDraft(const std::string& filepath) {
  if (!session_coordinator_ || filepath.empty()) {
    return;
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->project_file_editor_state.initialized ||
      session->project_file_editor_state.modified) {
    return;
  }

  const bool was_active = project_file_editor_.is_active();
  auto status = project_file_editor_.LoadFile(filepath);
  if (!status.ok()) {
    LOG_WARN("EditorManager", "Failed to rebase raw project editor: %s",
             status.message());
    return;
  }
  project_file_editor_.SetProject(&current_project_);
  project_file_editor_.set_active(was_active);
  session->project_file_editor_state = project_file_editor_.CaptureState();
}

absl::StatusOr<const project::YazeProject*>
EditorManager::PrepareActiveProjectContextForSave() {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded()) {
    return absl::FailedPreconditionError("No active ROM session");
  }

  CaptureRuntimeFeatureFlags();
  if (!active_project_context_session_id_.has_value() ||
      *active_project_context_session_id_ != session->session_id()) {
    return absl::FailedPreconditionError(
        "Active ROM session project context is not restored");
  }
  CaptureActiveProjectContext();
  if (!session->project_context.has_value()) {
    return absl::FailedPreconditionError(
        "Active ROM session has no project/save context");
  }
  return &*session->project_context;
}

void EditorManager::HandleUIActionRequest(UIActionRequestEvent::Action action) {
  using Action = UIActionRequestEvent::Action;
  switch (action) {
    case Action::kShowEmulator:
      if (ui_coordinator_) {
        ui_coordinator_->SetEmulatorVisible(true);
      }
      break;

    case Action::kShowSettings:
      // Toggle Settings panel in sidebar
      if (right_drawer_manager_) {
        right_drawer_manager_->ToggleDrawer(
            RightDrawerManager::DrawerType::kSettings);
      } else {
        SwitchToEditor(EditorType::kSettings);
      }
      break;

    case Action::kShowPanelBrowser:
      if (ui_coordinator_) {
        ui_coordinator_->ShowWindowBrowser();
      }
      break;

    case Action::kShowSearch:
      if (ui_coordinator_) {
        ui_coordinator_->ShowGlobalSearch();
      }
      break;

    case Action::kShowShortcuts:
      if (ui_coordinator_) {
        ui_coordinator_->ShowShortcutsBrowser();
      }
      break;

    case Action::kShowCommandPalette:
      if (ui_coordinator_) {
        ui_coordinator_->ShowCommandPalette();
      }
      break;

    case Action::kShowHelp:
      if (right_drawer_manager_) {
        // Toggle Help panel in sidebar
        right_drawer_manager_->ToggleDrawer(
            RightDrawerManager::DrawerType::kHelp);
      } else if (popup_manager_) {
        // Fallback to "About" dialog if sidebar not available
        popup_manager_->Show(PopupID::kAbout);
      }
      break;

    case Action::kShowAgentChatSidebar:
      if (right_drawer_manager_) {
        right_drawer_manager_->OpenDrawer(
            RightDrawerManager::DrawerType::kAgentChat);
      } else {
        SwitchToEditor(EditorType::kAgent);
      }
      break;

    case Action::kShowAgentProposalsSidebar:
      if (right_drawer_manager_) {
        right_drawer_manager_->OpenDrawer(
            RightDrawerManager::DrawerType::kProposals);
      }
      break;

    case Action::kOpenRom: {
      auto status = LoadRom();
      if (!status.ok()) {
        toast_manager_.Show(
            std::string("Open failed: ") + std::string(status.message()),
            ToastType::kError);
      }
    } break;

    case Action::kSaveRom:
      if (GetCurrentRom() && GetCurrentRom()->is_loaded()) {
        auto status = SaveRom();
        if (!absl::IsCancelled(status) && !status.ok()) {
          toast_manager_.Show(
              std::string("Save failed: ") + std::string(status.message()),
              ToastType::kError);
        }
      }
      break;

    case Action::kUndo:
      if (auto* current_editor = GetCurrentEditor()) {
        auto status = current_editor->Undo();
        if (!status.ok()) {
          toast_manager_.Show(
              std::string("Undo failed: ") + std::string(status.message()),
              ToastType::kError);
        }
      }
      break;

    case Action::kRedo:
      if (auto* current_editor = GetCurrentEditor()) {
        auto status = current_editor->Redo();
        if (!status.ok()) {
          toast_manager_.Show(
              std::string("Redo failed: ") + std::string(status.message()),
              ToastType::kError);
        }
      }
      break;

    case Action::kResetLayout:
      ResetWorkspaceLayout();
      break;
  }
}

void EditorManager::InitializeTestSuites() {
  auto& test_manager = test::TestManager::Get();

#ifdef YAZE_ENABLE_TESTING
  // Register comprehensive test suites
  test_manager.RegisterTestSuite(
      std::make_unique<test::CoreSystemsTestSuite>());
  test_manager.RegisterTestSuite(std::make_unique<test::IntegratedTestSuite>());
  test_manager.RegisterTestSuite(
      std::make_unique<test::PerformanceTestSuite>());
  test_manager.RegisterTestSuite(std::make_unique<test::UITestSuite>());
  test_manager.RegisterTestSuite(
      std::make_unique<test::RomDependentTestSuite>());

  // Register new E2E and ZSCustomOverworld test suites
  test_manager.RegisterTestSuite(std::make_unique<test::E2ETestSuite>());
  test_manager.RegisterTestSuite(
      std::make_unique<test::ZSCustomOverworldTestSuite>());
#endif

  // Register z3ed AI Agent test suites (requires gRPC)
#ifdef YAZE_WITH_GRPC
  test::RegisterZ3edTestSuites();
#endif

  // Update resource monitoring to track Arena state
  test_manager.UpdateResourceStats();
}

void EditorManager::Initialize(gfx::IRenderer* renderer,
                               const std::string& filename) {
  renderer_ = renderer;
  RegisterDefaultEditorFactories(&editor_registry_);
  SeedOracleProjectInRecents();

  // Inject the window manager into emulator and workspace_manager
  emulator_.set_window_manager(&window_manager_);
  workspace_manager_.set_window_manager(&window_manager_);

  // Point to a blank editor set when no ROM is loaded
  // current_editor_set_ = &blank_editor_set_;

  // Note: PopupManager is now initialized in constructor before
  // MenuOrchestrator This ensures all menu callbacks can safely call
  // popup_manager_.Show()

  RegisterEmulatorPanels();
  InitializeServices();
  SetupComponentCallbacks();

  // Apply sidebar state from settings AFTER registering callbacks
  // This triggers the callbacks but they should be safe now
  window_manager_.SetSidebarVisible(user_settings_.prefs().sidebar_visible,
                                    /*notify=*/false);
  window_manager_.SetSidebarExpanded(
      user_settings_.prefs().sidebar_panel_expanded,
      /*notify=*/false);
  window_manager_.SetStoredSidePanelWidth(
      user_settings_.prefs().sidebar_panel_width, /*notify=*/false);
  window_manager_.SetWindowBrowserCategoryWidth(
      user_settings_.prefs().panel_browser_category_width,
      /*notify=*/false);
  {
    const bool prefer_dashboard_only =
        dashboard_mode_override_ == StartupVisibility::kShow &&
        startup_editor_hint_.empty() && startup_panel_hints_.empty();
    if (!prefer_dashboard_only) {
      const std::string category = GetPreferredStartupCategory(
          user_settings_.prefs().sidebar_active_category, {});
      if (!category.empty()) {
        window_manager_.SetActiveCategory(category, /*notify=*/false);
        SyncEditorContextForCategory(category);
        auto it = user_settings_.prefs().panel_visibility_state.find(category);
        if (it != user_settings_.prefs().panel_visibility_state.end()) {
          window_manager_.RestoreVisibilityState(
              window_manager_.GetActiveSessionId(), it->second);
        }
      }
    }
  }

  if (pending_layout_defaults_reset_) {
    ResetWorkspaceLayout();
    pending_layout_defaults_reset_ = false;
  }

  // Initialize testing system only when tests are enabled
#ifdef YAZE_ENABLE_TESTING
  InitializeTestSuites();
#endif

  // TestManager will be updated when ROMs are loaded via SetCurrentRom calls

  InitializeShortcutSystem();

  // Open a startup ROM last. The post-load surface reads Settings (Default
  // Editor), which InitializeServices() loads; opening earlier used the
  // built-in defaults and always showed the editor picker.
  if (!filename.empty()) {
    // The post-load surface must see --startup_dashboard/--welcome (saved by
    // SetStartupLoadHints) and Settings > Test mode now; Application applies
    // them only after this returns.
    if (user_settings_.prefs().test_mode) {
      if (welcome_mode_override_ == StartupVisibility::kAuto) {
        welcome_mode_override_ = StartupVisibility::kHide;
      }
      if (dashboard_mode_override_ == StartupVisibility::kAuto) {
        dashboard_mode_override_ = StartupVisibility::kHide;
      }
    }
    ApplyStartupVisibilityOverrides();
    // Scripts and test launches pass --rom_file; they must not wait on the
    // load options dialog.
    PRINT_IF_ERROR(OpenRomOrProject(filename, LoadOptionsPrompt::kNoPrompt));
  }
}

void EditorManager::RegisterEmulatorPanels() {
  // Register emulator panels early (emulator Initialize might not be called).
  const std::vector<WindowDefinition> panel_definitions = {
      {.id = "emulator.cpu_debugger",
       .display_name = "CPU Debugger",
       .icon = ICON_MD_BUG_REPORT,
       .category = "Emulator",
       .priority = 10,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.ppu_viewer",
       .display_name = "PPU Viewer",
       .icon = ICON_MD_VIDEOGAME_ASSET,
       .category = "Emulator",
       .priority = 20,
       .presentation = WindowPresentationPolicy::CoreWorkspace()},
      {.id = "emulator.memory_viewer",
       .display_name = "Memory Viewer",
       .icon = ICON_MD_MEMORY,
       .category = "Emulator",
       .priority = 30,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.breakpoints",
       .display_name = "Breakpoints",
       .icon = ICON_MD_STOP,
       .category = "Emulator",
       .priority = 40,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.performance",
       .display_name = "Performance",
       .icon = ICON_MD_SPEED,
       .category = "Emulator",
       .priority = 50,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.ai_agent",
       .display_name = "AI Agent",
       .icon = ICON_MD_SMART_TOY,
       .category = "Emulator",
       .priority = 60,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.save_states",
       .display_name = "Save States",
       .icon = ICON_MD_SAVE,
       .category = "Emulator",
       .priority = 70,
       .presentation = WindowPresentationPolicy::Diagnostic().WithHost(
           "Command palette (placeholder: Coming Soon)")},
      {.id = "emulator.keyboard_config",
       .display_name = "Keyboard Config",
       .icon = ICON_MD_KEYBOARD,
       .category = "Emulator",
       .priority = 80,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.virtual_controller",
       .display_name = "Virtual Controller",
       .icon = ICON_MD_SPORTS_ESPORTS,
       .category = "Emulator",
       .priority = 85,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.apu_debugger",
       .display_name = "APU Debugger",
       .icon = ICON_MD_AUDIOTRACK,
       .category = "Emulator",
       .priority = 90,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "emulator.audio_mixer",
       .display_name = "Audio Mixer",
       .icon = ICON_MD_AUDIO_FILE,
       .category = "Emulator",
       .priority = 100,
       .presentation = WindowPresentationPolicy::OptionalPopOut()},
      {.id = "memory.hex_editor",
       .display_name = "Hex Editor",
       .icon = ICON_MD_MEMORY,
       .category = "Memory",
       .window_title = ICON_MD_MEMORY " Hex Editor",
       .priority = 10,
       .presentation = WindowPresentationPolicy::CoreWorkspace(),
       .legacy_ids = {"Memory Editor"}},
  };

  if (window_host_) {
    window_host_->RegisterPanels(panel_definitions);
    return;
  }

  for (const auto& definition : panel_definitions) {
    WindowDescriptor descriptor;
    descriptor.card_id = definition.id;
    descriptor.display_name = definition.display_name;
    descriptor.window_title = definition.window_title;
    descriptor.icon = definition.icon;
    descriptor.category = definition.category;
    descriptor.shortcut_hint = definition.shortcut_hint;
    descriptor.priority = definition.priority;
    descriptor.scope = definition.scope;
    descriptor.window_lifecycle = definition.window_lifecycle;
    descriptor.context_scope = definition.context_scope;
    descriptor.presentation = definition.presentation;
    descriptor.visibility_flag = definition.visibility_flag;
    descriptor.on_show = definition.on_show;
    descriptor.on_hide = definition.on_hide;

    for (const auto& legacy_id : definition.legacy_ids) {
      window_manager_.RegisterPanelAlias(legacy_id, definition.id);
    }

    window_manager_.RegisterWindow(descriptor);
    if (definition.visible_by_default) {
      window_manager_.OpenWindow(definition.id);
    }
  }
}

void EditorManager::InitializeServices() {
  // Initialize project file editor
  project_file_editor_.SetToastManager(&toast_manager_);

  // Initialize agent UI (no-op when agent UI is disabled)
  agent_ui_->Initialize(&toast_manager_, &proposal_drawer_,
                        right_drawer_manager_.get(), &window_manager_,
                        &user_settings_);
  agent_ui_->SetReviewActionCallback([this](const AgentReviewActionChip& chip) {
    return ExecuteAgentShowcaseAction(chip);
  });

  // Note: Unified gRPC Server is started from Application::Initialize()
  // after gRPC infrastructure is properly set up

  // Load critical user settings first
  status_ = user_settings_.Load();
  if (!status_.ok()) {
    LOG_WARN("EditorManager", "Failed to load user settings: %s",
             status_.ToString().c_str());
  }

  feature_hint_manager_.SetUserSettings(&user_settings_);
  feature_hint_manager_.SetToastManager(&toast_manager_);
  feature_hint_manager_.RegisterBuiltinHints();
  feature_hint_manager_.SetGuideCallback([this]() {
    if (popup_manager_) {
      popup_manager_->Show(PopupID::kComingFromZScream);
    }
  });

  // Wire theme persistence. Any successful theme application (selector click,
  // command-palette switch, programmatic call) stamps the name into prefs and
  // rides the existing debounced-save path. Decouples ThemeManager (singleton
  // in app/gui) from UserSettings (editor-layer) — ThemeManager holds only a
  // std::function.
  gui::ThemeManager::Get().SetPureBlackAccentRgb(
      user_settings_.prefs().pure_black_accent_rgb);
  gui::ThemeManager::Get().SetPreferredAppearanceThemes(
      user_settings_.prefs().dark_theme_name,
      user_settings_.prefs().light_theme_name);
  gui::ThemeManager::Get().SetInterfaceScale(user_settings_.prefs().ui_scale);
  gui::ThemeManager::Get().SetOnThemeChangedCallback(
      [this](const std::string& theme_name) {
        user_settings_.prefs().last_theme_name = theme_name;
        user_settings_.prefs().pure_black_accent_rgb =
            gui::ThemeManager::Get().GetPureBlackAccentRgb();
        settings_dirty_ = true;
        settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
      });
  i18n::LanguageManager::Get().SetOnLanguageChangedCallback(
      [this](const std::string& locale) {
        user_settings_.prefs().language_locale = locale;
        settings_dirty_ = true;
        settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
      });

  auto& prefs = user_settings_.prefs();
  i18n::LanguageManager::Get().SetLanguage(prefs.language_locale);

  // Apply the persisted font selection (defaults to index 0 = Karla).
  // Fonts were loaded by the window backend before EditorManager init, so
  // ImGui::GetIO().Fonts->Fonts is fully populated here.
  ::yaze::SetActiveFontIndex(prefs.font_family_index);
  if (!prefs.custom_font_path.empty()) {
    // An installed font the user picked in Settings. If it moved or no longer
    // parses, keep the bundled font and leave the setting for them to change.
    auto installed = ::yaze::LoadInstalledFont(prefs.custom_font_path);
    if (installed.ok()) {
      ::yaze::SetActiveFontIndex(*installed);
    } else {
      LOG_WARN("EditorManager", "Installed font not loaded: %s",
               std::string(installed.status().message()).c_str());
    }
  }

  prefs.switch_motion_profile = std::clamp(prefs.switch_motion_profile, 0, 2);
  gui::GetAnimator().SetMotionPreferences(
      prefs.reduced_motion,
      gui::Animator::ClampMotionProfile(prefs.switch_motion_profile));

  ApplyLayoutDefaultsMigrationIfNeeded();

  if (right_drawer_manager_) {
    // Rebuilding dock placement does not invalidate user-sized drawers.
    // Migrations that intentionally discard widths clear them in UserSettings.
    right_drawer_manager_->RestoreDrawerWidths(
        user_settings_.prefs().right_panel_widths);
    auto normalized_widths = user_settings_.prefs().right_panel_widths;
    MergeRightDrawerWidthPreferences(
        &normalized_widths, right_drawer_manager_->SerializeDrawerWidths());
    if (user_settings_.prefs().right_panel_widths != normalized_widths) {
      user_settings_.prefs().right_panel_widths = std::move(normalized_widths);
      settings_dirty_ = true;
      settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
    }
    right_drawer_manager_->SetDrawerWidthChangedCallback(
        [this](RightDrawerManager::DrawerType, float) {
          if (!right_drawer_manager_) {
            return;
          }
          MergeRightDrawerWidthPreferences(
              &user_settings_.prefs().right_panel_widths,
              right_drawer_manager_->SerializeDrawerWidths());
          settings_dirty_ = true;
          settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
        });
  }
  agent_ui_->ApplyUserSettingsDefaults();
  // Apply sprite naming preference globally.
  yaze::zelda3::SetPreferHmagicSpriteNames(
      user_settings_.prefs().prefer_hmagic_sprite_names);

  window_manager_.RestorePinnedState(user_settings_.prefs().pinned_panels);

  // Apply font scale after loading (only if ImGui context exists)
  if (ImGui::GetCurrentContext() != nullptr) {
    ImGui::GetStyle().FontScaleMain = user_settings_.prefs().font_global_scale;
  } else {
    LOG_WARN("EditorManager",
             "ImGui context not available; skipping FontScaleMain update");
  }

  // Restore the user's last theme. Empty (first run) or "Custom Accent"
  // (transient generated themes without a matching discovered preset) both
  // use the built-in appearance. Apply it here so an early, context-free
  // ThemeManager initialization cannot leave the backend's bootstrap style.
  const auto& last_theme = user_settings_.prefs().last_theme_name;
  const bool use_default_appearance =
      last_theme.empty() || last_theme == "Custom Accent";
  gui::ThemeManager::Get().ApplyTheme(
      use_default_appearance
          ? gui::ThemeManager::Get().ResolveAppearanceTheme(/*light=*/false)
          : last_theme);

  // Initialize WASM control and session APIs for browser/agent integration
#ifdef __EMSCRIPTEN__
  app::platform::WasmControlApi::Initialize(this);
  app::platform::WasmSessionBridge::Initialize(this);
  LOG_INFO("EditorManager", "WASM Control and Session APIs initialized");
#endif
}

void EditorManager::SetupComponentCallbacks() {
  SetupDialogCallbacks();
  SetupSidebarCallbacks();

  if (ui_coordinator_ && !user_settings_.prefs().show_welcome_on_startup) {
    ui_coordinator_->SetWelcomeScreenVisible(false);
    ui_coordinator_->SetWelcomeScreenManuallyClosed(true);
  }
}

bool EditorManager::WantsContinuousFrames() const {
  const auto* editors = GetCurrentEditorSet();
  const auto* music = editors
                          ? static_cast<const MusicEditor*>(
                                editors->GetExistingEditor(EditorType::kMusic))
                          : nullptr;
  return (music && music->IsPlaying()) || emulator_.running() ||
         gfx::Arena::Get().HasPendingTextures() ||
         pending_editor_deferred_actions_.load(std::memory_order_relaxed) > 0;
}

bool EditorManager::HasOpenEditor() const {
  return current_editor_ != nullptr &&
         window_manager_.GetActiveCategory() !=
             WorkspaceWindowManager::kDashboardCategory;
}

void EditorManager::ShowPostLoadSurface() {
  if (ui_coordinator_) {
    ui_coordinator_->SetWelcomeScreenVisible(false);
  }

  // 1. Never cover an editor the user already has open. Re-enter the same
  //    editor type so it binds to the newly loaded session.
  std::optional<EditorType> target;
  if (HasOpenEditor()) {
    target = current_editor_->type();
  }

  // 2. Settings > Editor Behavior > Default Editor.
  if (!target.has_value()) {
    switch (user_settings_.prefs().default_editor) {
      case 1:
        target = EditorType::kOverworld;
        break;
      case 2:
        target = EditorType::kDungeon;
        break;
      case 3:
        target = EditorType::kGraphics;
        break;
      case 4:
        target = EditorType::kMessage;
        break;
      default:
        break;
    }
  }

  // 3. The editor picker, unless it is suppressed (--startup_dashboard=hide
  //    or Settings > Test mode). Suppressed with no other choice: open the
  //    most recently used editor, else Dungeon.
  if (!target.has_value()) {
    if (!ui_coordinator_ || ui_coordinator_->ShouldShowDashboard()) {
      if (ui_coordinator_) {
        ui_coordinator_->SetEditorSelectionVisible(true);
      }
      // Suppress panel drawing until the user picks an editor.
      window_manager_.SetActiveCategory(
          WorkspaceWindowManager::kDashboardCategory, /*notify=*/false);
      return;
    }
    target =
        (dashboard_panel_ ? dashboard_panel_->MostRecentEditor() : std::nullopt)
            .value_or(EditorType::kDungeon);
  }

  if (ui_coordinator_) {
    ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
  }
  SwitchToEditor(*target, /*force_visible=*/true);
}

void EditorManager::InitializeShortcutSystem() {
  ShortcutDependencies shortcut_deps;
  shortcut_deps.editor_manager = this;
  shortcut_deps.editor_registry = &editor_registry_;
  shortcut_deps.menu_orchestrator = menu_orchestrator_.get();
  shortcut_deps.rom_file_manager = &rom_file_manager_;
  shortcut_deps.project_manager = &project_manager_;
  shortcut_deps.session_coordinator = session_coordinator_.get();
  shortcut_deps.ui_coordinator = ui_coordinator_.get();
  shortcut_deps.workspace_manager = &workspace_manager_;
  shortcut_deps.popup_manager = popup_manager_.get();
  shortcut_deps.toast_manager = &toast_manager_;
  shortcut_deps.window_manager = &window_manager_;
  shortcut_deps.user_settings = &user_settings_;

  ConfigureEditorShortcuts(shortcut_deps, &shortcut_manager_);
  ConfigureMenuShortcuts(shortcut_deps, &shortcut_manager_);
  ConfigurePanelShortcuts(shortcut_deps, &shortcut_manager_);
}

void EditorManager::OpenEditorAndPanelsFromFlags(
    const std::string& editor_name, const std::string& panels_str) {
  const bool has_editor = !editor_name.empty();
  const bool has_panels = !panels_str.empty();

  if (!has_editor && !has_panels) {
    return;
  }

  LOG_INFO("EditorManager",
           "Processing startup flags: editor='%s', panels='%s'",
           editor_name.c_str(), panels_str.c_str());

  std::optional<EditorType> editor_type_to_open =
      has_editor ? ParseEditorTypeFromString(editor_name) : std::nullopt;
  if (has_editor && !editor_type_to_open.has_value()) {
    LOG_WARN("EditorManager", "Unknown editor specified via flag: %s",
             editor_name.c_str());
  } else if (editor_type_to_open.has_value()) {
    // Use EditorActivator to ensure layouts and default panels are initialized
    SwitchToEditor(*editor_type_to_open, true, /*from_dialog=*/true);
  }

  // Open windows via WorkspaceWindowManager - works for any editor type
  if (!has_panels) {
    return;
  }

  const size_t session_id = GetCurrentSessionId();
  std::string last_known_category = window_manager_.GetActiveCategory();
  bool applied_category_from_panel = false;

  for (absl::string_view token :
       absl::StrSplit(panels_str, ',', absl::SkipWhitespace())) {
    if (token.empty()) {
      continue;
    }
    std::string panel_name = std::string(absl::StripAsciiWhitespace(token));
    LOG_DEBUG("EditorManager", "Attempting to open panel: '%s'",
              panel_name.c_str());

    const std::string lower_name = absl::AsciiStrToLower(panel_name);
    if (lower_name == "welcome" || lower_name == "welcome_screen") {
      if (ui_coordinator_) {
        ui_coordinator_->SetWelcomeScreenBehavior(StartupVisibility::kShow);
      }
      continue;
    }
    if (lower_name == "dashboard" || lower_name == "dashboard.main" ||
        lower_name == "editor_selection") {
      if (dashboard_panel_) {
        dashboard_panel_->Show();
      }
      if (ui_coordinator_) {
        ui_coordinator_->SetDashboardBehavior(StartupVisibility::kShow);
      }
      window_manager_.SetActiveCategory(
          WorkspaceWindowManager::kDashboardCategory,
          /*notify=*/false);
      continue;
    }

    // Special case: "Room <id>" opens a dungeon room
    if (absl::StartsWith(panel_name, "Room ")) {
      if (auto* editor_set = GetCurrentEditorSet()) {
        try {
          int room_id = std::stoi(panel_name.substr(5));
          event_bus_.Publish(
              JumpToRoomRequestEvent::Create(room_id, session_id));
        } catch (const std::exception& e) {
          LOG_WARN("EditorManager", "Invalid room ID format: %s",
                   panel_name.c_str());
        }
      }
      continue;
    }

    std::optional<std::string> resolved_panel;
    if (window_manager_.GetWindowDescriptor(session_id, panel_name)) {
      resolved_panel = panel_name;
    } else {
      for (const auto& [prefixed_id, descriptor] :
           window_manager_.GetAllWindowDescriptors()) {
        const std::string base_id = StripSessionPrefix(prefixed_id);
        const std::string card_lower = absl::AsciiStrToLower(base_id);
        const std::string display_lower =
            absl::AsciiStrToLower(descriptor.display_name);

        if (card_lower == lower_name || display_lower == lower_name) {
          resolved_panel = base_id;
          break;
        }
      }
    }

    if (!resolved_panel.has_value()) {
      LOG_WARN("EditorManager",
               "Unknown panel '%s' from --open_panels (known count: %zu)",
               panel_name.c_str(),
               window_manager_.GetAllWindowDescriptors().size());
      continue;
    }

    if (window_manager_.OpenWindow(session_id, *resolved_panel)) {
      const auto* descriptor =
          window_manager_.GetWindowDescriptor(session_id, *resolved_panel);
      if (descriptor != nullptr) {
        const EditorType type =
            EditorRegistry::GetEditorTypeFromCategory(descriptor->category);
        const auto ensure_status = EnsureEditorAssetsLoaded(type);
        if (!ensure_status.ok()) {
          LOG_WARN("EditorManager", "Failed to load assets for panel '%s': %s",
                   resolved_panel->c_str(), ensure_status.message().data());
        }
      }
      if (descriptor && !applied_category_from_panel &&
          descriptor->category != WorkspaceWindowManager::kDashboardCategory) {
        window_manager_.SetActiveCategory(descriptor->category);
        applied_category_from_panel = true;
      } else if (!applied_category_from_panel && descriptor &&
                 descriptor->category.empty() && !last_known_category.empty()) {
        window_manager_.SetActiveCategory(last_known_category);
      }
    } else {
      LOG_WARN("EditorManager", "Failed to show panel '%s'",
               resolved_panel->c_str());
    }
  }
}

void EditorManager::ApplyStartupVisibility(const AppConfig& config) {
  welcome_mode_override_ = config.welcome_mode;
  dashboard_mode_override_ = config.dashboard_mode;
  sidebar_mode_override_ = config.sidebar_mode;
  ApplyStartupVisibilityOverrides();
}

void EditorManager::SetStartupLoadHints(const AppConfig& config) {
  startup_editor_hint_ = config.startup_editor;
  startup_panel_hints_ = config.open_panels;
  welcome_mode_override_ = config.welcome_mode;
  dashboard_mode_override_ = config.dashboard_mode;
  sidebar_mode_override_ = config.sidebar_mode;
}

void EditorManager::ApplyLayoutDefaultsMigrationIfNeeded() {
  constexpr int kTargetRevision =
      UserSettings::kLatestPanelLayoutDefaultsRevision;
  const int previous_revision =
      user_settings_.prefs().panel_layout_defaults_revision;
  if (!user_settings_.ApplyPanelLayoutDefaultsRevision(kTargetRevision)) {
    return;
  }

  const bool includes_workspace_reset_revision =
      previous_revision <
          UserSettings::kLastWorkspaceResetPanelLayoutDefaultsRevision &&
      kTargetRevision >=
          UserSettings::kLastWorkspaceResetPanelLayoutDefaultsRevision;
  pending_layout_defaults_reset_ =
      pending_layout_defaults_reset_ || includes_workspace_reset_revision;
  settings_dirty_ = true;
  settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();

  LOG_INFO("EditorManager",
           "Applied panel layout defaults migration %d -> %d (%s)",
           previous_revision, kTargetRevision,
           includes_workspace_reset_revision ? "workspace reset"
                                             : "targeted preferences");
}

std::string EditorManager::GetPreferredStartupCategory(
    const std::string& saved_category,
    const std::vector<std::string>& available_categories) const {
  const std::string preferred =
      PreferStartupCategory(saved_category, available_categories);
  if (preferred.empty()) {
    return preferred;
  }

  return preferred;
}

void EditorManager::SetAssetLoadMode(AssetLoadMode mode) {
  asset_load_mode_ = mode;
}

void EditorManager::ApplyStartupVisibilityOverrides() {
  if (ui_coordinator_) {
    ui_coordinator_->SetWelcomeScreenBehavior(welcome_mode_override_);
    ui_coordinator_->SetDashboardBehavior(dashboard_mode_override_);
  }

  if (sidebar_mode_override_ != StartupVisibility::kAuto) {
    const bool sidebar_visible =
        sidebar_mode_override_ == StartupVisibility::kShow;
    window_manager_.SetSidebarVisible(sidebar_visible, /*notify=*/false);
    if (ui_coordinator_) {
      ui_coordinator_->SetPanelSidebarVisible(sidebar_visible);
    }
  }

  // Force sidebar panel to collapse if Welcome Screen or Dashboard is explicitly shown
  // This prevents visual overlap/clutter on startup
  if (welcome_mode_override_ == StartupVisibility::kShow ||
      dashboard_mode_override_ == StartupVisibility::kShow) {
    window_manager_.SetSidebarExpanded(false, /*notify=*/false);
  }

  if (dashboard_panel_) {
    if (dashboard_mode_override_ == StartupVisibility::kHide) {
      dashboard_panel_->Hide();
    } else if (dashboard_mode_override_ == StartupVisibility::kShow) {
      dashboard_panel_->Show();
    }
  }
}

void EditorManager::ProcessStartupActions(const AppConfig& config) {
  if (has_pending_project_open_attention()) {
    deferred_startup_action_ = [this, config]() {
      ProcessStartupActions(config);
    };
    return;
  }
  ApplyStartupVisibility(config);
  // Handle startup editor and panels
  std::string panels_str;
  for (size_t i = 0; i < config.open_panels.size(); ++i) {
    if (i > 0)
      panels_str += ",";
    panels_str += config.open_panels[i];
  }
  OpenEditorAndPanelsFromFlags(config.startup_editor, panels_str);
  // The Proposal panel stays in Project while its target editor is active;
  // off-category windows draw only when pinned.
  if (std::find(config.open_panels.begin(), config.open_panels.end(),
                "proposal.workbench") != config.open_panels.end()) {
    window_manager_.SetWindowPinned(GetCurrentSessionId(), "proposal.workbench",
                                    true);
  }

  // Handle jump targets
  if (config.jump_to_room >= 0) {
    if (current_project_.project_opened() &&
        IsCurrentProjectContextOwnedBySession(GetCurrentSessionId())) {
      startup_room_target_ =
          StartupRoomTarget{{GetCurrentSessionId(), current_project_.filepath},
                            config.jump_to_room};
    }
    event_bus_.Publish(JumpToRoomRequestEvent::Create(config.jump_to_room,
                                                      GetCurrentSessionId()));
    if (config.graphics_entrance >= 0) {
      auto* editors = GetCurrentEditorSet();
      auto* dungeon =
          editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                  : nullptr;
      if (dungeon)
        dungeon->SetGraphicsPreviewEntrance(config.graphics_entrance);
    }
  }
  if (config.jump_to_map >= 0) {
    // The navigation handler loads project assets before validating the target
    // against the editor's displayed capacity (including project Lyra maps).
    event_bus_.Publish(JumpToMapRequestEvent::Create(config.jump_to_map,
                                                     GetCurrentSessionId()));
  }
}

absl::Status EditorManager::LoadAssetsForMode(uint64_t loading_handle) {
  switch (asset_load_mode_) {
    case AssetLoadMode::kLazy:
      return LoadAssetsLazy(loading_handle);
    case AssetLoadMode::kFull:
    case AssetLoadMode::kAuto:
    default:
      return LoadAssets(loading_handle);
  }
}

void EditorManager::ResetAssetState(RomSession* session) {
  if (!session) {
    return;
  }
  session->ResetGraphicsDisplay();
  session->game_data_loaded = false;
  session->editor_initialized.fill(false);
  session->editor_assets_loaded.fill(false);
}

void EditorManager::MarkEditorInitialized(RomSession* session,
                                          EditorType type) {
  if (!session) {
    return;
  }
  const size_t index = EditorTypeIndex(type);
  if (index < session->editor_initialized.size()) {
    session->editor_initialized[index] = true;
  }
}

void EditorManager::MarkEditorLoaded(RomSession* session, EditorType type) {
  if (!session) {
    return;
  }
  const size_t index = EditorTypeIndex(type);
  if (index < session->editor_assets_loaded.size()) {
    session->editor_assets_loaded[index] = true;
  }
}

void EditorManager::RestoreEditorLayoutAfterAssets(RomSession* session,
                                                   EditorType type) {
  if (!session || !layout_manager_) {
    return;
  }

  const size_t index = EditorTypeIndex(type);
  if (!EditorRegistry::IsPanelBasedEditor(type) ||
      index >= session->editor_initialized.size() ||
      !session->editor_initialized[index] ||
      window_manager_.GetActiveSessionId() != session->session_id()) {
    return;
  }

  const std::string category = EditorRegistry::GetEditorCategory(type);
  // Session switching can happen before a lazily loaded editor registers its
  // panels. Repeat the persisted visibility pass once those descriptors exist.
  const auto visibility_it =
      user_settings_.prefs().panel_visibility_state.find(category);
  if (visibility_it != user_settings_.prefs().panel_visibility_state.end()) {
    window_manager_.RestoreVisibilityState(session->session_id(),
                                           visibility_it->second);
  }

  // Only the active category owns the shared dock tree. A cross-category
  // activation will refresh its layout immediately after the category switch.
  if (window_manager_.GetActiveCategory() == category &&
      layout_manager_->IsLayoutInitialized(type)) {
    editor_activator_.InitializeEditorLayout(type);
  }
}

void EditorManager::RestoreActiveEditorLayoutAfterAssets(RomSession* session) {
  const EditorType type = EditorRegistry::GetEditorTypeFromCategory(
      window_manager_.GetActiveCategory());
  RestoreEditorLayoutAfterAssets(session, type);
}

bool EditorManager::EditorRequiresGameData(EditorType type) const {
  switch (type) {
    case EditorType::kOverworld:
    case EditorType::kDungeon:
    case EditorType::kGraphics:
    case EditorType::kPalette:
    case EditorType::kScreen:
    case EditorType::kSprite:
    case EditorType::kMessage:
      return true;
    default:
      return false;
  }
}

bool EditorManager::EditorInitRequiresGameData(EditorType type) const {
  return type == EditorType::kMessage;
}

std::vector<EditorType> EditorManager::CollectEditorsToPreload(
    EditorSet* editor_set) const {
  std::unordered_set<EditorType> types;

  auto add_type = [&types](EditorType type) {
    switch (type) {
      case EditorType::kUnknown:
      case EditorType::kEmulator:
      case EditorType::kSettings:
      case EditorType::kAgent:
        return;
      default:
        types.insert(type);
        return;
    }
  };

  auto add_category = [&](const std::string& category) {
    if (category.empty() ||
        category == WorkspaceWindowManager::kDashboardCategory) {
      return;
    }
    add_type(EditorRegistry::GetEditorTypeFromCategory(category));
  };

  const size_t session_id = GetCurrentSessionId();
  bool used_startup_hints = false;

  if (!startup_editor_hint_.empty()) {
    if (auto startup_type = ParseEditorTypeFromString(startup_editor_hint_)) {
      add_type(*startup_type);
      used_startup_hints = true;
    }
  }

  for (const auto& panel_name : startup_panel_hints_) {
    if (panel_name.empty()) {
      continue;
    }

    if (const auto* descriptor =
            window_manager_.GetWindowDescriptor(session_id, panel_name)) {
      add_category(descriptor->category);
      used_startup_hints = true;
      continue;
    }

    const std::string lower_name = absl::AsciiStrToLower(panel_name);
    for (const auto& [prefixed_id, descriptor] :
         window_manager_.GetAllWindowDescriptors()) {
      const std::string base_id = StripSessionPrefix(prefixed_id);
      const std::string card_lower = absl::AsciiStrToLower(base_id);
      const std::string display_lower =
          absl::AsciiStrToLower(descriptor.display_name);
      if (card_lower == lower_name || display_lower == lower_name) {
        add_category(descriptor.category);
        used_startup_hints = true;
        break;
      }
    }
  }

  if (used_startup_hints) {
    return std::vector<EditorType>(types.begin(), types.end());
  }

  if (dashboard_mode_override_ == StartupVisibility::kShow) {
    return {};
  }

  if (editor_set) {
    for (auto* editor : editor_set->active_editors_) {
      if (editor != nullptr && *editor->active()) {
        add_type(editor->type());
      }
    }
  }

  if (current_editor_ != nullptr) {
    add_type(current_editor_->type());
  }

  add_category(window_manager_.GetActiveCategory());

  for (const auto& window_id :
       window_manager_.GetVisibleWindowIds(session_id)) {
    if (const auto* descriptor =
            window_manager_.GetWindowDescriptor(session_id, window_id)) {
      add_category(descriptor->category);
    }
  }

  return std::vector<EditorType>(types.begin(), types.end());
}

Editor* EditorManager::GetEditorByType(EditorType type,
                                       EditorSet* editor_set) const {
  return editor_set ? editor_set->GetEditor(type) : nullptr;
}

Editor* EditorManager::ResolveEditorForCategory(const std::string& category) {
  if (category.empty() ||
      category == WorkspaceWindowManager::kDashboardCategory) {
    return nullptr;
  }

  auto* editor_set = GetCurrentEditorSet();
  if (!editor_set) {
    return nullptr;
  }

  EditorType type = EditorRegistry::GetEditorTypeFromCategory(category);
  switch (type) {
    case EditorType::kAgent:
      return nullptr;
    case EditorType::kEmulator:
    case EditorType::kSettings:
    case EditorType::kUnknown:
      return nullptr;
    default:
      return GetEditorByType(type, editor_set);
  }
}

EditorContextSnapshot EditorManager::GetEditorContextSnapshot(
    const std::string& category) {
  EditorContextSnapshot snapshot;
  snapshot.category = category;
  Editor* editor = ResolveEditorForCategory(category);
  if (editor == nullptr) {
    return snapshot;
  }

  snapshot = editor->BuildContextSnapshot();
  if (snapshot.category.empty()) {
    snapshot.category = category;
  }
  if (snapshot.semantic_owner.empty()) {
    snapshot.semantic_owner = snapshot.category;
  }

  const EditorExperimentPolicy policy =
      EditorRegistry::GetExperimentPolicy(editor->type());
  snapshot.experiment.experimental = policy.experimental;
  snapshot.experiment.acknowledged =
      !policy.experimental || user_settings_.prefs().show_experimental_editors;
  switch (policy.disabled_save_posture) {
    case ExperimentalSavePosture::kDefensiveBackup:
      snapshot.experiment.save_posture = "Defensive backup";
      break;
    case ExperimentalSavePosture::kReadOnly:
      snapshot.experiment.save_posture = "Guarded / read-only";
      break;
    case ExperimentalSavePosture::kNormal:
    default:
      snapshot.experiment.save_posture = "Normal";
      break;
  }
  if (EditorRegistry::ShouldWarnAboutExperimentalEditor(
          editor->type(), user_settings_.prefs().show_experimental_editors)) {
    snapshot.diagnostics.push_back({
        .id = "experimental_editor",
        .severity = EditorContextDiagnosticSeverity::kWarning,
        .message = absl::StrFormat("%s is experimental; save posture: %s",
                                   snapshot.category,
                                   snapshot.experiment.save_posture),
    });
  }
  return snapshot;
}

void EditorManager::SyncEditorContextForCategory(const std::string& category) {
  if (Editor* resolved = ResolveEditorForCategory(category)) {
    SetCurrentEditor(resolved);
  } else if (!category.empty() &&
             category != WorkspaceWindowManager::kDashboardCategory) {
    LOG_DEBUG("EditorManager", "No editor context available for category '%s'",
              category.c_str());
  }
}

absl::Status EditorManager::InitializeEditorForType(EditorType type,
                                                    EditorSet* editor_set,
                                                    Rom* rom) {
  if (!editor_set) {
    return absl::FailedPreconditionError("No editor set available");
  }

  auto* editor = GetEditorByType(type, editor_set);
  if (!editor) {
    return absl::OkStatus();
  }
  editor->Initialize();
  return absl::OkStatus();
}

absl::Status EditorManager::EnsureGameDataLoaded() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::FailedPreconditionError("No active session");
  }
  if (session->game_data_loaded) {
    return absl::OkStatus();
  }
  if (!session->rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  zelda3::LoadOptions graphics_options;
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   session->ResolveOverworldPaletteLayout());
  if (session->project_context &&
      (session->project_context->hack_manifest.graphics_sheet_layout()
           .pointer_layout ||
       core::GfxSheetSource::Selected(*session->project_context))) {
    auto gfx_sheet_layout =
        core::ResolveGfxSheetLayout(session->rom, *session->project_context);
    if (!gfx_sheet_layout.ok()) {
      if (IsRomIdentityMismatch()) {
        // Default stays refuse; name where the user can adopt the new hash.
        return absl::Status(
            gfx_sheet_layout.status().code(),
            absl::StrFormat(
                "%s. To accept this ROM, use Adopt Current ROM Hash in ROM "
                "Information, or Use Current ROM Hash in Settings > Project "
                "> ROM Identity.",
                gfx_sheet_layout.status().message()));
      }
      return gfx_sheet_layout.status();
    }
    graphics_options.gfx_sheet_layout = *std::move(gfx_sheet_layout);
    if (core::GfxSheetSource::Selected(*session->project_context)) {
      ASSIGN_OR_RETURN(graphics_options.gfx_sheet_source,
                       core::GfxSheetSource::Load(*session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
    graphics_options.expand_rom = false;
  }
  RETURN_IF_ERROR(
      zelda3::LoadGameData(session->rom, session->game_data, graphics_options));
  session->ReloadGraphicsDisplay();

  auto* game_data = &session->game_data;
  auto* editor_set = &session->editors;
  editor_set->SetGameData(game_data);
  gfx::PaletteManager::Get().Initialize(game_data);

  ContentRegistry::Context::SetGameData(game_data);
  session->game_data_loaded = true;

  return absl::OkStatus();
}

absl::Status EditorManager::EnsureEditorAssetsLoaded(EditorType type) {
  if (type == EditorType::kUnknown) {
    return absl::OkStatus();
  }

  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session) {
    return absl::OkStatus();
  }

  if (!session->rom.is_loaded()) {
    if (!EditorRegistry::UpdateAllowedWithoutLoadedRom(type)) {
      return absl::OkStatus();
    }
    const size_t index = EditorTypeIndex(type);
    if (index >= session->editor_initialized.size()) {
      return absl::InvalidArgumentError("Invalid editor type");
    }
    if (EditorInitRequiresGameData(type)) {
      return absl::OkStatus();
    }
    bool initialized_now = false;
    if (!session->editor_initialized[index]) {
      RETURN_IF_ERROR(
          InitializeEditorForType(type, &session->editors, &session->rom));
      MarkEditorInitialized(session, type);
      initialized_now = true;
    }
    if (initialized_now) {
      RestoreEditorLayoutAfterAssets(session, type);
    }
    return absl::OkStatus();
  }

  const size_t index = EditorTypeIndex(type);
  if (index >= session->editor_initialized.size()) {
    return absl::InvalidArgumentError("Invalid editor type");
  }

  if (EditorInitRequiresGameData(type)) {
    RETURN_IF_ERROR(EnsureGameDataLoaded());
  }

  bool initialized_now = false;
  if (!session->editor_initialized[index]) {
    RETURN_IF_ERROR(
        InitializeEditorForType(type, &session->editors, &session->rom));
    MarkEditorInitialized(session, type);
    initialized_now = true;
  }

  if (EditorRequiresGameData(type)) {
    RETURN_IF_ERROR(EnsureGameDataLoaded());
  }

  bool loaded_now = false;
  if (!session->editor_assets_loaded[index]) {
    auto* editor = GetEditorByType(type, &session->editors);
    if (editor) {
      RETURN_IF_ERROR(editor->Load());
    }
    MarkEditorLoaded(session, type);
    loaded_now = true;
  }

  if (initialized_now || loaded_now) {
    RestoreEditorLayoutAfterAssets(session, type);
  }

  return absl::OkStatus();
}

void EditorManager::RefreshHackWorkflowBackend() {
  hack_workflow_backend_ =
      workflow::CreateHackWorkflowBackendForProject(&current_project_);
  ContentRegistry::Context::SetHackWorkflowBackend(
      hack_workflow_backend_.get());
}

/**
 * @brief Load a ROM file into a new or existing session
 *
 * DELEGATION:
 * - File dialog: util::FileDialogWrapper
 * - ROM loading: RomFileManager::LoadRom()
 * - Session management: EditorManager (searches for empty session or creates
 * new)
 * - Dependency injection: ConfigureEditorDependencies()
 * - Asset loading: LoadAssetsForMode() (calls Initialize/Load based on mode)
 * - UI updates: UICoordinator (hides welcome, shows editor selection)
 *
 * FLOW:
 * 1. Show file dialog and get filename
 * 2. Check for duplicate sessions (prevent opening same ROM twice)
 * 3. Load ROM via RomFileManager into temp_rom
 * 4. Find empty session or create new session
 * 5. Move ROM into session and set current pointers
 * 6. Configure editor dependencies for the session
 * 7. Load editor assets (full or lazy mode)
 * 8. Update UI state and recent files
 */
absl::Status EditorManager::LoadRom() {
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kOpenRomDialog,
           GetCurrentSessionId()})) {
    return absl::OkStatus();
  }

  return LoadRomInternal();
}

absl::Status EditorManager::LoadAssets(uint64_t passed_handle) {
  auto* current_rom = GetCurrentRom();
  auto* current_editor_set = GetCurrentEditorSet();
  if (!current_rom || !current_editor_set) {
    return absl::FailedPreconditionError("No ROM or editor set loaded");
  }

  auto* current_session = session_coordinator_->GetActiveRomSession();
  if (!current_session) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  zelda3::LoadOptions graphics_options;
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   current_session->ResolveOverworldPaletteLayout());
  RETURN_IF_ERROR(current_session->CheckPaletteBoundAssetReload(
      *graphics_options.overworld_palette_layout));
  if (current_session->project_context &&
      (current_session->project_context->hack_manifest.graphics_sheet_layout()
           .pointer_layout ||
       core::GfxSheetSource::Selected(*current_session->project_context))) {
    if (current_session->editors.HasPendingGraphicsChanges() ||
        current_session->HasPendingGfxGroupChanges() ||
        gfx::PaletteManager::Get().HasUnsavedChanges(
            &current_session->game_data)) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload refused while model edits are "
          "pending");
    }
    ASSIGN_OR_RETURN(
        graphics_options.gfx_sheet_layout,
        core::ResolveGfxSheetLayout(current_session->rom,
                                    *current_session->project_context));
    if (core::GfxSheetSource::Selected(*current_session->project_context)) {
      ASSIGN_OR_RETURN(
          graphics_options.gfx_sheet_source,
          core::GfxSheetSource::Load(*current_session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
    graphics_options.expand_rom = false;
  } else if ((current_session->game_data.gfx_sheet_source ||
              (current_session->game_data.gfx_sheet_layout &&
               current_session->game_data.gfx_sheet_layout->explicit_layout))) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout reload requires its bound project "
        "declaration");
  }
  const bool explicit_graphics_load =
      graphics_options.overworld_palette_layout->has_any_extension() ||
      graphics_options.gfx_sheet_source.has_value() ||
      (graphics_options.gfx_sheet_layout &&
       graphics_options.gfx_sheet_layout->explicit_layout);
  if (explicit_graphics_load) {
    // LoadGameData stages explicit layouts. A stream failure must precede
    // display retirement, palette release and editor initialization/reset.
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
  }
  ResetAssetState(current_session);

  auto start_time = std::chrono::steady_clock::now();

#ifdef __EMSCRIPTEN__
  // Use passed handle if provided, otherwise create new one
  auto loading_handle =
      passed_handle != 0
          ? static_cast<app::platform::WasmLoadingManager::LoadingHandle>(
                passed_handle)
          : app::platform::WasmLoadingManager::BeginLoading(
                "Loading Editor Assets");

  // Progress starts at 10% (ROM already loaded), goes to 100%
  constexpr float kStartProgress = 0.10f;
  constexpr float kEndProgress = 1.0f;
  constexpr int kTotalSteps = 11;  // Graphics + 8 editors + profiler + finish
  int current_step = 0;
  auto update_progress = [&](const std::string& message) {
    current_step++;
    float progress =
        kStartProgress + (kEndProgress - kStartProgress) *
                             (static_cast<float>(current_step) / kTotalSteps);
    app::platform::WasmLoadingManager::UpdateProgress(loading_handle, progress);
    app::platform::WasmLoadingManager::UpdateMessage(loading_handle, message);
  };
  // RAII guard to ensure loading indicator is closed even on early return
  auto cleanup_loading = [&]() {
    app::platform::WasmLoadingManager::EndLoading(loading_handle);
  };
  struct LoadingGuard {
    std::function<void()> cleanup;
    bool dismissed = false;
    ~LoadingGuard() {
      if (!dismissed)
        cleanup();
    }
    void dismiss() { dismissed = true; }
  } loading_guard{cleanup_loading};
#else
  (void)passed_handle;  // Unused on non-WASM
#endif

  // Set renderer for emulator (lazy initialization happens in Run())
  if (renderer_) {
    emulator_.set_renderer(renderer_);
  }

  const auto preload_editor_list = CollectEditorsToPreload(current_editor_set);
  const std::unordered_set<EditorType> preload_types(
      preload_editor_list.begin(), preload_editor_list.end());

  // Initialize only the editors needed for the current startup surface. This
  // registers their windows and sets up editor-specific resources before Load().
  struct InitStep {
    EditorType type;
    bool mark_loaded;
  };
  const InitStep init_steps[] = {
      {EditorType::kOverworld, false}, {EditorType::kMessage, false},
      {EditorType::kGraphics, false},  {EditorType::kScreen, false},
      {EditorType::kSprite, false},    {EditorType::kPalette, false},
      {EditorType::kAssembly, true},   {EditorType::kMusic, false},
      {EditorType::kDungeon, false},
  };
  for (const auto& step : init_steps) {
    if (!preload_types.contains(step.type)) {
      continue;
    }
    if (auto* editor = current_editor_set->GetEditor(step.type)) {
      editor->Initialize();
      MarkEditorInitialized(current_session, step.type);
      if (step.mark_loaded) {
        MarkEditorLoaded(current_session, step.type);
      }
    }
  }

#ifdef __EMSCRIPTEN__
  update_progress("Loading graphics sheets...");
#endif
  // Load all Zelda3-specific data (metadata, palettes, gfx groups, graphics)
  gfx::PaletteManager::Get().ReleaseSession(&current_session->game_data);
  if (!explicit_graphics_load) {
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
  }
  current_session->game_data_loaded = true;

  current_session->ReloadGraphicsDisplay();

  // Propagate GameData to editors that already exist; future editors inherit it
  // on first construction via EditorSet.
  auto* game_data = &current_session->game_data;
  current_editor_set->SetGameData(game_data);
  gfx::PaletteManager::Get().Initialize(game_data);

  struct LoadStep {
    EditorType type;
    const char* progress_message;
  };
  const LoadStep load_steps[] = {
      {EditorType::kOverworld, "Loading overworld..."},
      {EditorType::kDungeon, "Loading dungeons..."},
      {EditorType::kScreen, "Loading screen editor..."},
      {EditorType::kGraphics, "Loading graphics editor..."},
      {EditorType::kSprite, "Loading sprites..."},
      {EditorType::kMessage, "Loading messages..."},
      {EditorType::kMusic, "Loading music..."},
      {EditorType::kPalette, "Loading palettes..."},
  };
  for (const auto& step : load_steps) {
    if (!preload_types.contains(step.type)) {
      continue;
    }
#ifdef __EMSCRIPTEN__
    update_progress(step.progress_message);
#endif
    if (auto* editor = current_editor_set->GetEditor(step.type)) {
      RETURN_IF_ERROR(editor->Load());
      MarkEditorLoaded(current_session, step.type);
    }
  }

#ifdef __EMSCRIPTEN__
  update_progress("Finishing up...");
#endif

  // Set up RightDrawerManager with session's settings editor
  if (right_drawer_manager_) {
    auto* settings = current_editor_set->GetSettingsPanel();
    right_drawer_manager_->SetSettingsPanel(settings);
  }

  // Apply user preferences to status bar
  status_bar_.SetEnabled(user_settings_.prefs().show_status_bar);

  RestoreActiveEditorLayoutAfterAssets(current_session);

  gfx::PerformanceProfiler::Get().PrintSummary();

#ifdef __EMSCRIPTEN__
  // Dismiss the guard and manually close - we completed successfully
  loading_guard.dismiss();
  app::platform::WasmLoadingManager::EndLoading(loading_handle);
#endif

  auto end_time = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
      end_time - start_time);
  LOG_DEBUG("EditorManager", "ROM assets loaded in %lld ms", duration.count());

  return absl::OkStatus();
}

absl::Status EditorManager::LoadAssetsLazy(uint64_t passed_handle) {
  auto* current_rom = GetCurrentRom();
  auto* current_editor_set = GetCurrentEditorSet();
  if (!current_rom || !current_editor_set) {
    return absl::FailedPreconditionError("No ROM or editor set loaded");
  }

  auto* current_session = session_coordinator_->GetActiveRomSession();
  if (!current_session) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  zelda3::LoadOptions graphics_options;
  ASSIGN_OR_RETURN(graphics_options.overworld_palette_layout,
                   current_session->ResolveOverworldPaletteLayout());
  RETURN_IF_ERROR(current_session->CheckPaletteBoundAssetReload(
      *graphics_options.overworld_palette_layout));
  bool explicit_graphics_loaded = false;
  if (graphics_options.overworld_palette_layout->has_any_extension() ||
      (current_session->project_context &&
       (current_session->project_context->hack_manifest.graphics_sheet_layout()
            .pointer_layout ||
        core::GfxSheetSource::Selected(*current_session->project_context)))) {
    if (current_session->editors.HasPendingGraphicsChanges() ||
        current_session->HasPendingGfxGroupChanges() ||
        gfx::PaletteManager::Get().HasUnsavedChanges(
            &current_session->game_data)) {
      return absl::FailedPreconditionError(
          "Explicit graphics layout reload refused while model edits are "
          "pending");
    }
    ASSIGN_OR_RETURN(
        graphics_options.gfx_sheet_layout,
        core::ResolveGfxSheetLayout(current_session->rom,
                                    *current_session->project_context));
    if (core::GfxSheetSource::Selected(*current_session->project_context)) {
      ASSIGN_OR_RETURN(
          graphics_options.gfx_sheet_source,
          core::GfxSheetSource::Load(*current_session->project_context));
    }
    if (!graphics_options.gfx_sheet_layout->explicit_layout)
      graphics_options.gfx_sheet_layout
          .reset();  // Keep legacy ROM decoding semantics.
    graphics_options.expand_rom = false;
    RETURN_IF_ERROR(zelda3::LoadGameData(
        *current_rom, current_session->game_data, graphics_options));
    explicit_graphics_loaded = true;
  } else if ((current_session->game_data.gfx_sheet_source ||
              (current_session->game_data.gfx_sheet_layout &&
               current_session->game_data.gfx_sheet_layout->explicit_layout))) {
    return absl::FailedPreconditionError(
        "Explicit graphics layout reload requires its bound project "
        "declaration");
  }
  ResetAssetState(current_session);
  if (explicit_graphics_loaded) {
    gfx::PaletteManager::Get().ReleaseSession(&current_session->game_data);
    current_session->game_data_loaded = true;
    current_session->ReloadGraphicsDisplay();
    current_editor_set->SetGameData(&current_session->game_data);
    gfx::PaletteManager::Get().Initialize(&current_session->game_data);
    ContentRegistry::Context::SetGameData(&current_session->game_data);
  }

#ifdef __EMSCRIPTEN__
  // Use passed handle if provided, otherwise create new one
  auto loading_handle =
      passed_handle != 0
          ? static_cast<app::platform::WasmLoadingManager::LoadingHandle>(
                passed_handle)
          : app::platform::WasmLoadingManager::BeginLoading(
                "Loading ROM (lazy assets)");
  auto cleanup_loading = [&]() {
    app::platform::WasmLoadingManager::EndLoading(loading_handle);
  };
  struct LoadingGuard {
    std::function<void()> cleanup;
    bool dismissed = false;
    ~LoadingGuard() {
      if (!dismissed) {
        cleanup();
      }
    }
    void dismiss() { dismissed = true; }
  } loading_guard{cleanup_loading};
#else
  (void)passed_handle;  // Unused on non-WASM
#endif

  // Set renderer for emulator (lazy initialization happens in Run())
  if (renderer_) {
    emulator_.set_renderer(renderer_);
  }

  // Wire settings panel to right panel manager for the current session.
  if (right_drawer_manager_) {
    auto* settings = current_editor_set->GetSettingsPanel();
    right_drawer_manager_->SetSettingsPanel(settings);
  }

  // Apply user preferences to status bar
  status_bar_.SetEnabled(user_settings_.prefs().show_status_bar);

#ifdef __EMSCRIPTEN__
  loading_guard.dismiss();
  app::platform::WasmLoadingManager::EndLoading(loading_handle);
#endif

  LOG_INFO("EditorManager", "Lazy asset mode: editor assets deferred");
  return absl::OkStatus();
}

/**
 * @brief Save the current ROM file
 *
 * DELEGATION:
 * - Editor data saving: Each editor's Save() method (overworld, dungeon, etc.)
 * - ROM file writing: RomFileManager::SaveRom()
 *
 * RESPONSIBILITIES STILL IN EDITORMANAGER:
 * - Coordinating editor saves (dungeon maps, overworld maps, graphics sheets)
 * - Checking feature flags to determine what to save
 * - Accessing current session's editors
 *
 * This stays in EditorManager because it requires knowledge of all editors
 * and the order in which they must be saved to maintain ROM integrity.
 */
absl::Status EditorManager::CheckRomWritePolicy(
    const std::optional<std::string>& target_filename) {
  return rom_lifecycle_.CheckRomWritePolicy(GetCurrentRom(), target_filename);
}

absl::Status EditorManager::CheckOracleRomSafetyPreSave(Rom* rom) {
  return rom_lifecycle_.CheckOracleRomSafetyPreSave(rom);
}

bool EditorManager::HasPendingRomSaveConfirmation() const {
  return rom_lifecycle_.HasPendingRomSaveConfirmation();
}

bool EditorManager::PendingRomSaveMatchesActiveSession() const {
  if (!session_coordinator_) {
    return false;
  }
  return rom_lifecycle_.PendingRomSaveMatchesSession(GetCurrentSessionIndex(),
                                                     GetCurrentRom());
}

void EditorManager::CancelPendingRomSave(bool hide_popups) {
  rom_lifecycle_.CancelPendingRomSaveRequest();

  if (!hide_popups || !popup_manager_) {
    return;
  }
  for (const char* popup :
       {PopupID::kRomWriteConfirm, PopupID::kDungeonPotItemSaveConfirm,
        PopupID::kWriteConflictWarning, PopupID::kSaveAs}) {
    if (popup_manager_->IsVisible(popup)) {
      popup_manager_->Hide(popup);
    }
  }
}

absl::Status EditorManager::StartPendingRomSave(
    const std::optional<std::string>& save_as_filename) {
  auto* rom = GetCurrentRom();
  if (!session_coordinator_ || !session_coordinator_->GetActiveRomSession() ||
      !rom) {
    return absl::FailedPreconditionError("No active ROM session");
  }

  rom_lifecycle_.StartPendingRomSave(save_as_filename, GetCurrentSessionIndex(),
                                     rom);
  return absl::OkStatus();
}

void EditorManager::FinishPendingRomSaveAttempt(const absl::Status& status) {
  // Toasts fade; keep each save outcome in yaze.log for later diagnosis.
  if (status.ok()) {
    LOG_INFO("EditorManager", "ROM save completed");
  } else if (!absl::IsCancelled(status)) {
    LOG_ERROR("EditorManager", "ROM save failed: %s",
              std::string(status.message()).c_str());
  }
  rom_lifecycle_.FinishPendingRomSaveAttempt(status);
}

absl::Status EditorManager::SaveCurrentSession(bool allow_dialogs) {
  const std::filesystem::path descriptor(current_project_.filepath);
  if (!descriptor.empty() && descriptor.filename() == "project.yaze" &&
      SessionHasPendingUnsavedWork(GetCurrentSessionIndex())) {
    std::error_code error;
    const auto packet =
        descriptor.parent_path().parent_path() / "proposal.json";
    if (std::filesystem::exists(packet, error))
      return SaveProposalDraftImpl(/*export_feedback=*/true);
    if (error)
      return absl::FailedPreconditionError(error.message());
  }
  return SaveCurrentSessionImpl(allow_dialogs);
}

absl::Status EditorManager::SaveCurrentSessionImpl(bool allow_dialogs) {
  // An established ROM save owns its confirmation and one-shot exemptions.
  if (rom_lifecycle_.HasPendingRomSave()) {
    if (!allow_dialogs)
      return absl::FailedPreconditionError("A ROM save is already pending");
    return SaveRom();
  }
  if (!session_coordinator_ || !session_coordinator_->GetActiveRomSession()) {
    return absl::FailedPreconditionError("No active ROM session");
  }
  if (auto* message = static_cast<MessageEditor*>(
          GetCurrentEditorSet()->GetExistingEditor(EditorType::kMessage));
      message && message->HasUnpublishedMessageSourceChanges()) {
    return absl::FailedPreconditionError(
        "Expanded message source has unpublished edits; use Preview and "
        "Publish in the Message editor before saving");
  }
  CaptureActiveProjectEditingState();
  if (core::GfxSheetSource::Selected(current_project_)) {
    if (!SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
      return CompletePendingProjectNativeSave();
    RETURN_IF_ERROR(SaveProject());
    if (!allow_dialogs &&
        SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
      return absl::FailedPreconditionError(
          "Save left unsaved project or ROM work");
    return absl::OkStatus();
  }
  const size_t session_id = GetCurrentSessionId();
  const size_t session_index = GetCurrentSessionIndex();
  CaptureActiveProjectContext();
  ASSIGN_OR_RETURN(const auto binding,
                   rom_lifecycle_.CaptureProjectEditingSaveBinding(
                       session_id, SessionHasPendingRomWork(session_index),
                       current_project_));
  RETURN_IF_ERROR(rom_lifecycle_.SaveProjectWorkBeforeRomSave(
      binding, allow_dialogs, MakeActiveProjectEditingSaveCallbacks()));
  if (GetCurrentSessionId() != session_id) {
    return absl::FailedPreconditionError(
        "The active session changed while saving project work");
  }
  if (SessionHasPendingRomWork(GetCurrentSessionIndex())) {
    RETURN_IF_ERROR(SaveRom());
  } else {
    RETURN_IF_ERROR(CompletePendingProjectNativeSave());
  }
  if (!allow_dialogs && SessionHasPendingUnsavedWork(session_index))
    return absl::FailedPreconditionError(
        "Save left unsaved project or ROM work");
  return absl::OkStatus();
}

absl::Status EditorManager::CompletePendingProjectNativeSave() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  const auto* rom = GetCurrentRom();
  if (session == nullptr || !session->native_save_completion_pending ||
      rom_lifecycle_.HasPendingRomSave() ||
      !current_project_.project_opened() || rom == nullptr ||
      !rom->is_loaded() || rom->filename().empty()) {
    return absl::OkStatus();
  }
  return RecordCompletedNativeSave(current_project_, rom->filename(),
                                   session->native_save_completion_save_as,
                                   /*rom_written=*/false);
}

absl::Status EditorManager::SaveRom() {
  // Do not let an autosave or an unrelated Ctrl+S replace a Save As request
  // while one of its confirmation dialogs is still open.
  if (rom_lifecycle_.HasPendingRomSave()) {
    if (rom_lifecycle_.HasBlockingSaveConfirmation()) {
      return absl::CancelledError("Save pending confirmation");
    }
    // Preserve the established request after programmatic confirmation too.
    // Older callers use ConfirmRomWrite(); SaveRom() rather than the popup's
    // ResumePendingRomSave() helper.
    return ResumePendingRomSave();
  }
  RETURN_IF_ERROR(StartPendingRomSave(std::nullopt));
  auto status = SaveRomInternal(std::nullopt);
  FinishPendingRomSaveAttempt(status);
  return status;
}

absl::Status EditorManager::SaveRomAs(const std::string& filename) {
  if (filename.empty()) {
    return absl::InvalidArgumentError("No filename provided for save as");
  }
  if (rom_lifecycle_.HasPendingRomSave() &&
      rom_lifecycle_.HasPendingRomSaveConfirmation()) {
    return absl::CancelledError("Save pending confirmation");
  }
  RETURN_IF_ERROR(StartPendingRomSave(filename));
  auto status = SaveRomInternal(filename);
  FinishPendingRomSaveAttempt(status);
  return status;
}

absl::Status EditorManager::ResumePendingRomSave() {
  if (!rom_lifecycle_.HasPendingRomSave()) {
    rom_lifecycle_.ResetPendingSaveState();
    return absl::FailedPreconditionError("No pending ROM save to resume");
  }
  if (!PendingRomSaveMatchesActiveSession()) {
    CancelPendingRomSave(/*hide_popups=*/true);
    return absl::FailedPreconditionError(
        "Pending ROM save belongs to a different session");
  }

  const auto save_as_filename = rom_lifecycle_.pending_rom_save_as_filename();
  auto status = SaveRomInternal(save_as_filename);
  FinishPendingRomSaveAttempt(status);
  return status;
}

namespace {

int RequireStrictIntArg(const nlohmann::json& body, const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    throw std::invalid_argument(std::string("Missing required integer: ") +
                                field);
  }
  const auto& v = body.at(field);
  if (v.is_boolean() || !v.is_number_integer()) {
    throw std::invalid_argument(std::string(field) + " must be an integer");
  }
  const int64_t val = v.get<int64_t>();
  if (val < std::numeric_limits<int>::min() ||
      val > std::numeric_limits<int>::max()) {
    throw std::invalid_argument(std::string(field) + " is out of int range");
  }
  return static_cast<int>(val);
}

std::optional<int> OptionalStrictIntArg(const nlohmann::json& body,
                                        const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return std::nullopt;
  }
  return RequireStrictIntArg(body, field);
}

std::string OptionalStringArg(const nlohmann::json& body, const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return "";
  }
  if (!body.at(field).is_string()) {
    throw std::invalid_argument(std::string(field) + " must be a string");
  }
  return body.at(field).get<std::string>();
}

std::string RequireNonEmptyStringArg(const nlohmann::json& body,
                                     const char* field) {
  std::string value = OptionalStringArg(body, field);
  absl::StripAsciiWhitespace(&value);
  if (value.empty()) {
    throw std::invalid_argument(std::string(field) +
                                " must be a non-empty string");
  }
  return value;
}

bool OptionalBoolArg(const nlohmann::json& body, const char* field,
                     bool fallback) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return fallback;
  }
  if (!body.at(field).is_boolean()) {
    throw std::invalid_argument(std::string(field) + " must be a boolean");
  }
  return body.at(field).get<bool>();
}

int HttpStatusForAbsl(const absl::Status& status, int default_status = 422) {
  if (absl::IsInvalidArgument(status))
    return 400;
  if (absl::IsNotFound(status))
    return 404;
  if (absl::IsFailedPrecondition(status) || absl::IsAborted(status))
    return 409;
  return default_status;
}

absl::Status AbslStatusForHttp(int http_status, std::string_view message) {
  switch (http_status) {
    case 400:
      return absl::InvalidArgumentError(message);
    case 404:
      return absl::NotFoundError(message);
    case 409:
      return absl::FailedPreconditionError(message);
    default:
      return absl::UnavailableError(message);
  }
}

nlohmann::json SerializeReviewCardForControl(const AgentReviewCard& card) {
  nlohmann::json item =
      nlohmann::json::parse(SerializeAgentReviewCard(card), nullptr, false);
  if (!item.is_object()) {
    item = nlohmann::json::object();
  }
  if (!card.file_path.empty()) {
    item["file_path"] = card.file_path.string();
  }
  item["action_count"] = BuildEffectiveReviewActions(card).size();
  return item;
}

}  // namespace

void EditorManager::RefreshWorkflowActionsIfChanged() {
  if (!ui_coordinator_) {
    return;
  }
  Rom* current_rom = GetCurrentRom();
  const bool rom_loaded = current_rom != nullptr && current_rom->is_loaded();
  const bool proj_opened = current_project_.project_opened();
  const size_t sid = GetCurrentSessionId();
  if (workflow_refresh_cached_ && workflow_project_opened_ == proj_opened &&
      workflow_project_filepath_ == current_project_.filepath &&
      workflow_rom_ptr_ == current_rom && workflow_rom_loaded_ == rom_loaded &&
      workflow_session_id_ == sid) {
    return;
  }
  workflow_refresh_cached_ = true;
  workflow_project_opened_ = proj_opened;
  workflow_project_filepath_ = current_project_.filepath;
  workflow_rom_ptr_ = current_rom;
  workflow_rom_loaded_ = rom_loaded;
  workflow_session_id_ = sid;
  ++workflow_refresh_count_for_test_;
  ui_coordinator_->RefreshWorkflowActions();
}

absl::Status EditorManager::ExecuteAgentShowcaseAction(
    const AgentReviewActionChip& chip) {
  nlohmann::json req = {{"command", chip.command}};
  if (chip.command == "proposal.load") {
    if (chip.proposal_path.empty()) {
      return absl::InvalidArgumentError(
          "Proposal action missing proposal_path");
    }
    std::error_code ec;
    const auto path = std::filesystem::absolute(
        current_project_.project_opened()
            ? current_project_.GetAbsolutePath(chip.proposal_path)
            : chip.proposal_path,
        ec);
    if (ec) {
      return absl::InvalidArgumentError("Cannot resolve proposal path");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return absl::NotFoundError("Could not read proposal: " + path.string());
    }
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    const auto packet = nlohmann::json::parse(bytes, nullptr, false);
    if (!packet.is_object()) {
      return absl::InvalidArgumentError("Proposal must be a JSON object");
    }
    const auto tag = [&](const char* key) -> std::string_view {
      const auto it = packet.find(key);
      return it != packet.end() && it->is_string()
                 ? std::string_view(it->get_ref<const std::string&>())
                 : std::string_view{};
    };
    const auto schema = tag("schema");
    if (schema == core::kActorProposalSchema) {
      return ReviewCharacterPacket(bytes);
    }
    req["path"] = path.string();
    if (schema == kLiveProposalSchema || schema == kLiveProposalSchemaV2) {
      if (!current_project_.project_opened() || !GetCurrentRom() ||
          !GetCurrentRom()->is_loaded()) {
        return absl::FailedPreconditionError("Open the proposal's ROM project");
      }
      // Bind this click to the packet bytes and the same active project used
      // to resolve its path. The offer loads attachments and selects the packet.
      req["command"] = "proposal.offer";
      req["proposal_sha256"] = core::ComputeSourceArtifactSha256(bytes);
      req["expected"] =
          nlohmann::json::parse(ExecuteEditorControl(R"({"command":"status"})"))
              .at("state");
    } else if (tag("format") != kProposalOverlayFormat) {
      return absl::InvalidArgumentError("Unsupported proposal format");
    }
  } else if (chip.command == "dungeon.select") {
    if (!chip.room_id.has_value()) {
      return absl::InvalidArgumentError("dungeon.select requires room_id");
    }
    req["room"] = *chip.room_id;
  } else if (chip.command == "wall_kit.preview") {
    if (!chip.room_id.has_value()) {
      return absl::InvalidArgumentError("wall_kit.preview requires room_id");
    }
    req["room_id"] = *chip.room_id;
    if (!chip.kit_id.empty())
      req["kit_id"] = chip.kit_id;
    if (chip.profile_id.has_value())
      req["profile_id"] = *chip.profile_id;
    if (chip.clear)
      req["clear"] = true;
  } else if (chip.command == "overworld.select") {
    if (!chip.map_id.has_value()) {
      return absl::InvalidArgumentError("overworld.select requires map_id");
    }
    req["map_id"] = *chip.map_id;
    if (chip.tile_x.has_value() && chip.tile_y.has_value()) {
      req["tile_x"] = *chip.tile_x;
      req["tile_y"] = *chip.tile_y;
    }
  } else if (chip.command == "graphics.select") {
    if (chip.sheet_id.has_value()) {
      req["sheet_id"] = *chip.sheet_id;
    } else if (!chip.asset_id.empty()) {
      req["asset_id"] = chip.asset_id;
    } else {
      return absl::InvalidArgumentError(
          "graphics.select requires sheet_id or asset_id");
    }
    if (chip.page.has_value()) {
      req["page"] = *chip.page;
    }
  } else if (chip.command == "sprite.select") {
    if (!chip.sprite_id.has_value()) {
      return absl::InvalidArgumentError("sprite.select requires sprite_id");
    }
    req["sprite_id"] = *chip.sprite_id;
  } else if (chip.command == "panel.open") {
    req["panel"] = chip.panel;
    req["focus"] = true;
  } else if (chip.command == "editor.switch") {
    req["editor"] = chip.editor;
  } else {
    return absl::InvalidArgumentError("Unsupported review action command: " +
                                      chip.command);
  }

  const std::string raw = ExecuteEditorControl(req.dump());
  const auto resp = nlohmann::json::parse(raw, nullptr, false);
  if (!resp.is_object()) {
    return absl::InternalError("Invalid response from ExecuteEditorControl");
  }
  if (resp.value("status", std::string()) == "ok") {
    return absl::OkStatus();
  }
  return AbslStatusForHttp(resp.value("http_status", 500),
                           resp.value("error", "Editor control failed"));
}

std::string EditorManager::ExecuteEditorControl(const std::string& request) {
#ifdef YAZE_WITH_JSON
  using nlohmann::json;
  CaptureActiveProjectEditingState();
  json response = {{"protocol", "yaze-editor-control/v1"},
                   {"status", "ok"},
                   {"http_status", 200}};
  response["capabilities"]["commands"] = {"status",
                                          "project.open",
                                          "project.rom.swap",
                                          "project.save",
                                          "project.reload",
                                          "project.lock.yield",
                                          "project.lock.reacquire",
                                          "project.build",
                                          "project.build.cancel",
                                          "project.run",
                                          "dungeon.select",
                                          "proposal.load",
                                          "panel.hide",
                                          "panel.open",
                                          "editor.switch",
                                          "overworld.select",
                                          "graphics.select",
                                          "sprite.select",
                                          "wall_kit.preview",
                                          "review.publish",
                                          "review.list",
                                          "review.dismiss",
                                          "overworld.stencil.apply",
                                          "proposal.offer",
                                          "overworld.cells.read",
                                          "atlas.focus",
                                          "progression.focus"};
  if (ImGui::GetCurrentContext() &&
      (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)) {
    response["capabilities"]["commands"].push_back("workspace.view.open");
  }
#ifdef _WIN32
  const auto pid = _getpid();
#else
  const auto pid = getpid();
#endif
  const auto rom_sha256 = [](const Rom& rom) {
    return core::ComputeSourceArtifactSha256(std::string_view(
        reinterpret_cast<const char*>(rom.data()), rom.size()));
  };
  auto fail = [&](int code, const std::string& message) {
    response["status"] = "error";
    response["http_status"] = code;
    response["error"] = message;
  };
  try {
    const auto body = json::parse(request);
    const std::string command = body.at("command").get<std::string>();
    response["command"] = command;
    auto path_argument = [&]() -> std::string {
      const auto path = body.at("path").get<std::string>();
      if (path.empty() || path.find('\0') != std::string::npos ||
          !std::filesystem::path(path).is_absolute()) {
        throw std::invalid_argument("path must be an absolute local path");
      }
      return path;
    };
    auto dungeon_editor = [&]() -> DungeonEditorV2* {
      auto* editors = GetCurrentEditorSet();
      return editors
                 ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                 : nullptr;
    };
    const auto hash_argument = [](const json& value) {
      const auto hash = value.get<std::string>();
      if (hash.size() != 64 ||
          !std::all_of(hash.begin(), hash.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
          })) {
        throw std::invalid_argument(
            "SHA256 must contain 64 lowercase hexadecimal characters");
      }
      return hash;
    };
    // The caller names the exact editor it inspected; any other process,
    // session, project, ROM file or ROM bytes refuses the command.
    const auto expected_editor_matches = [&](const json& expected) {
      for (const auto* field : {"pid", "session_id"}) {
        if (!expected.at(field).is_number_integer() || expected.at(field) < 0 ||
            (std::string_view(field) == "pid" && expected.at(field) == 0)) {
          throw std::invalid_argument(
              "expected pid and session_id must be valid nonnegative integers");
        }
      }
      const auto expected_path = [&](const char* field) {
        const auto value = expected.at(field).get<std::string>();
        if (value.empty() || value.find('\0') != std::string::npos ||
            !std::filesystem::path(value).is_absolute()) {
          throw std::invalid_argument(std::string("expected ") + field +
                                      " must be an absolute local path");
        }
        return value;
      };
      const auto project_path = expected_path("project_path");
      const auto current_rom_path = expected_path("rom_path");
      const auto current_sha256 = hash_argument(expected.at("rom_sha256"));
      const auto* rom = GetCurrentRom();
      return current_project_.project_opened() && rom && rom->is_loaded() &&
             expected.at("pid") == pid &&
             expected.at("session_id") == GetCurrentSessionId() &&
             SessionCoordinator::PathsReferToSameBackingFile(
                 project_path, current_project_.filepath) &&
             SessionCoordinator::PathsReferToSameBackingFile(current_rom_path,
                                                             rom->filename()) &&
             current_sha256 == rom_sha256(*rom);
    };
    if (command == "status") {
      // Read-only; usable before a ROM is opened.
    } else if (command == "project.open") {
      const auto path = path_argument();
      const auto extension = std::filesystem::path(path).extension();
      if (extension != ".yaze" && extension != ".zsproj" &&
          extension != ".yazeproj") {
        fail(400, "project.open requires a .yaze, .zsproj or .yazeproj path");
      } else if (HasAnySessionPendingUnsavedWork() ||
                 HasPendingUnsavedSessionAction()) {
        fail(409, "Project switch blocked: " + DescribeAllPendingUnsavedWork());
      } else if (current_project_.filepath != path) {
        // No implicit save/discard and no repair/file picker fallback.
        const auto status = OpenRomOrProjectInternal(path, false);
        if (!status.ok())
          fail(422, std::string(status.message()));
      }
    } else if (command == "project.save" || command == "project.build" ||
               command == "project.build.cancel" || command == "project.run") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Project command expected identity does not match the active "
             "editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before a project command");
      } else if (command == "project.build") {
        QueueBuildCurrentProject();
        const auto queued = ContentRegistry::Context::build_workflow_status();
        if (queued.state == ProjectWorkflowState::kFailure) {
          fail(422, queued.detail);
        }
      } else if (command == "project.build.cancel") {
        if (!project_manager_.HasActiveProjectBuildForOrigin(
                GetCurrentSessionId(), current_project_.filepath)) {
          fail(409, "No running build belongs to this project session");
        } else {
          CancelQueuedProjectBuild();
        }
      } else {
        const auto status = command == "project.save"
                                ? SaveCurrentSession(/*allow_dialogs=*/false)
                                : RunCurrentProject();
        if (!status.ok()) {
          fail(422, std::string(status.message()));
        }
      }
    } else if (command == "workspace.view.open") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409, "View expected identity does not match the active editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before opening a view");
      } else {
        const auto type = body.at("kind").get<std::string>();
        const auto& id = body.at("id");
        const auto placement = body.value("placement", std::string("docked"));
        const auto mode_str = body.value("mode", std::string("workbench"));
        if (!id.is_number_integer() || id < 0 || id > 0xFFFF ||
            (placement != "docked" && placement != "detached") ||
            (mode_str != "workbench" && mode_str != "focused")) {
          throw std::invalid_argument(
              "View needs an unsigned 16-bit ID, docked or detached placement, "
              "and workbench or focused mode");
        }
        const ProjectViewMode mode = mode_str == "focused"
                                         ? ProjectViewMode::kFocused
                                         : ProjectViewMode::kWorkbench;
        const auto status = OpenProjectView(
            type, id.get<int>(),
            placement == "detached" ? ProjectViewPlacement::kDetached
                                    : ProjectViewPlacement::kDocked,
            body.value("focus", false), /*restore=*/false, std::nullopt, mode);
        if (!status.ok()) {
          fail(absl::IsNotFound(status)             ? 404
               : absl::IsInvalidArgument(status)    ? 400
               : absl::IsFailedPrecondition(status) ? 409
                                                    : 422,
               std::string(status.message()));
        } else {
          response["requested_view"] = {
              {"kind", type},
              {"id", id},
              {"placement", placement},
              {"mode", mode_str},
              {"key", ProjectViewKey(type, id.get<int>(), mode)}};
        }
      }
    } else if (command == "project.rom.swap") {
      const auto path = path_argument();
      const auto candidate_sha256 = hash_argument(body.at("candidate_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      if (HasAnySessionPendingUnsavedWork() ||
          HasPendingUnsavedSessionAction()) {
        fail(409, "ROM swap blocked by pending work or action: " +
                      DescribeAllPendingUnsavedWork());
      } else if (!identity_matches) {
        fail(409,
             "ROM swap expected identity does not match the active editor");
      } else {
        const auto status = SwapProjectRom(path, candidate_sha256);
        if (!status.ok()) {
          fail(absl::IsAborted(status) ? 409 : 422,
               std::string(status.message()));
        }
      }
    } else if (command == "overworld.stencil.apply") {
      const auto path = path_argument();
      const auto stencil_sha256 = hash_argument(body.at("stencil_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      std::ifstream file(path, std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
      if (!file.good() && !file.eof()) {
        fail(422, "Stencil file could not be read");
      } else if (core::ComputeSourceArtifactSha256(bytes) != stencil_sha256) {
        fail(409, "Stencil file does not match stencil_sha256");
      } else if (HasAnySessionPendingUnsavedWork() ||
                 HasPendingUnsavedSessionAction()) {
        fail(409, "Stencil blocked by pending work or action: " +
                      DescribeAllPendingUnsavedWork());
      } else if (!identity_matches) {
        fail(409, "Stencil expected identity does not match the active editor");
      } else {
        const auto stencil = json::parse(bytes);
        if (stencil.at("schema").get<std::string>() !=
            "yaze.overworld_tile16_stencil.v1") {
          throw std::invalid_argument(
              "Stencil schema must be yaze.overworld_tile16_stencil.v1");
        }
        const int map_id = stencil.at("map_id").get<int>();
        std::vector<GuardedTileCell> cells;
        for (const auto& cell : stencil.at("cells")) {
          const auto tile = [&](const char* field) {
            const int value = cell.at(field).get<int>();
            if (value < 0 || value > 0xFFFF) {
              throw std::invalid_argument(std::string("Stencil ") + field +
                                          " must be a Tile16 ID");
            }
            return static_cast<uint16_t>(value);
          };
          cells.push_back({cell.at("x").get<int>(), cell.at("y").get<int>(),
                           tile("expected"), tile("proposed")});
        }
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editors = GetCurrentEditorSet();
        auto* overworld =
            editors
                ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
                : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else {
          SwitchToEditor(EditorType::kOverworld, true);
          const auto changed = overworld->ApplyTile16Stencil(map_id, cells);
          if (!changed.ok()) {
            fail(absl::IsFailedPrecondition(changed.status()) ? 409 : 422,
                 std::string(changed.status().message()));
          } else {
            response["map_id"] = map_id;
            response["cells"] = cells.size();
            response["cells_changed"] = *changed;
            response["stencil_sha256"] = stencil_sha256;
          }
        }
      }
    } else if (command == "proposal.offer") {
      // Live overworld proposal: preview only. Nothing is written until the
      // person at the editor accepts it in the Proposals panel, so unsaved
      // work does not block an offer.
      const auto path = path_argument();
      const auto proposal_sha256 = hash_argument(body.at("proposal_sha256"));
      const bool identity_matches =
          expected_editor_matches(body.at("expected"));
      std::ifstream file(path, std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
      if (!file.good() && !file.eof()) {
        fail(422, "Proposal file could not be read");
      } else if (core::ComputeSourceArtifactSha256(bytes) != proposal_sha256) {
        fail(409, "Proposal file does not match proposal_sha256");
      } else if (!identity_matches) {
        fail(409,
             "Proposal expected identity does not match the active editor");
      } else if (json::parse(bytes).value("schema", std::string{}) ==
                 core::kActorProposalSchema) {
        const auto status = ReviewCharacterPacket(bytes);
        if (!status.ok())
          fail(absl::IsFailedPrecondition(status) ? 409 : 422,
               std::string(status.message()));
        else {
          const auto actor = json::parse(bytes);
          response["id"] = actor.at("id");
          response["target"] = actor.at("target");
        }
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editors = GetCurrentEditorSet();
        auto* overworld =
            editors
                ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
                : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else {
          auto proposal = ParseLiveProposal(
              bytes, overworld->overworld().materialized_map_count(),
              zelda3::kNumTile16Individual);
          absl::Status images = proposal.status();
          if (proposal.ok()) {
            proposal->packet_path = path;
            proposal->packet_sha256 = proposal_sha256;
            images = LoadLiveProposalAttachments(*proposal);
          }
          if (!images.ok()) {
            fail(422, std::string(images.message()));
          } else {
            const std::string id = proposal->id;
            const std::string title = proposal->title;
            const int map_id = proposal->map_id;
            const size_t cells = proposal->cells.size();
            const size_t attachments = proposal->attachments.size();
            const size_t notes = proposal->notes.size();
            const std::vector<int> maps = LiveProposalMaps(*proposal);
            json groups = json::array();
            for (int g = 0; g < static_cast<int>(proposal->groups.size());
                 ++g) {
              groups.push_back(
                  {{"id", proposal->groups[g].id},
                   {"label", proposal->groups[g].label},
                   {"cells", LiveProposalGroupCellCount(*proposal, g)}});
            }
            const auto offered =
                overworld->OfferLiveProposal(*std::move(proposal));
            if (!offered.ok()) {
              fail(absl::IsFailedPrecondition(offered.status()) ? 409 : 422,
                   std::string(offered.status().message()));
            } else {
              SwitchToEditor(EditorType::kOverworld, true);
              window_manager_.OpenWindow(OverworldPanelIds::kLiveProposals);
              toast_manager_.Show(
                  absl::StrFormat("New proposal: %s (map 0x%02X)", title,
                                  map_id),
                  ToastType::kInfo);
              response["id"] = id;
              response["map_id"] = map_id;
              response["cells"] = cells;
              response["maps"] = maps;
              response["groups"] = std::move(groups);
              response["notes"] = notes;
              response["ready"] = offered->ready;
              response["conflicts"] = offered->conflicts;
              response["already_applied"] = offered->already_applied;
              response["attachments"] = attachments;
              response["feedback_path"] =
                  overworld->live_proposals().Selected()->feedback_path;
            }
          }
        }
      }
    } else if (command == "overworld.cells.read") {
      // Read-only: live Tile16 values (unsaved edits included) for a proposal
      // author's `expected`. The response's `state` is the matching identity.
      // Range-check before narrowing: get<int>() would wrap 2^32 + 5 to 5.
      const auto small_int = [](const json& value, const char* field) {
        if (!value.is_number_integer() ||
            (value.is_number_unsigned() ? value.get<uint64_t>() > 0xFFFF
                                        : value.get<int64_t>() < -0xFFFF ||
                                              value.get<int64_t>() > 0xFFFF)) {
          throw std::invalid_argument(std::string(field) +
                                      " must be a small integer");
        }
        return value.get<int>();
      };
      const int map_id = small_int(body.at("map_id"), "map_id");
      std::vector<std::pair<int, int>> wanted;
      if (body.contains("cells")) {
        if (!body.at("cells").is_array() ||
            body.at("cells").size() > kLiveProposalMapCells) {
          // One map per read; a multi-map proposal reads each map in turn.
          throw std::invalid_argument("cells must be an array of at most 1024");
        }
        for (const auto& cell : body.at("cells")) {
          wanted.emplace_back(small_int(cell.at("x"), "x"),
                              small_int(cell.at("y"), "y"));
        }
      } else {
        for (int y = 0; y < 32; ++y) {
          for (int x = 0; x < 32; ++x)
            wanted.emplace_back(x, y);
        }
      }
      const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
      auto* editors = GetCurrentEditorSet();
      auto* overworld =
          editors
              ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
              : nullptr;
      if (!loaded.ok()) {
        fail(422, std::string(loaded.message()));
      } else if (!overworld) {
        fail(503, "Overworld editor is unavailable");
      } else {
        json cells = json::array();
        for (const auto& [x, y] : wanted) {
          const auto tile = overworld->ReadLiveMapCell(map_id, x, y);
          if (!tile.ok()) {
            fail(absl::IsFailedPrecondition(tile.status()) ? 409 : 422,
                 std::string(tile.status().message()));
            break;
          }
          cells.push_back({{"x", x}, {"y", y}, {"tile16", *tile}});
        }
        if (response["status"] == "ok") {
          response["map_id"] = map_id;
          response["cells"] = std::move(cells);
        }
      }
    } else if (command == "dungeon.select" || command == "proposal.load") {
      int room = -1;
      std::string path;
      std::string mode_str = "workbench";
      std::string placement_str = "docked";
      if (command == "dungeon.select") {
        if (!body.at("room").is_number_integer()) {
          throw std::invalid_argument("room must be an integer from 0 to 295");
        }
        room = body.at("room").get<int>();
        if (room < 0 || room >= 296) {
          throw std::invalid_argument("room must be an integer from 0 to 295");
        }
        mode_str = body.value("mode", std::string("workbench"));
        placement_str = body.value("placement", std::string("docked"));
        if ((mode_str != "workbench" && mode_str != "focused") ||
            (placement_str != "docked" && placement_str != "detached")) {
          throw std::invalid_argument(
              "mode must be workbench or focused and placement docked or "
              "detached");
        }
      } else {
        path = path_argument();
      }
      if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (auto* dungeon = dungeon_editor()) {
          if (command == "dungeon.select") {
            if (mode_str == "focused") {
              const auto status = OpenProjectView(
                  "room", room,
                  placement_str == "detached" ? ProjectViewPlacement::kDetached
                                              : ProjectViewPlacement::kDocked,
                  body.value("focus", false), /*restore=*/false, std::nullopt,
                  ProjectViewMode::kFocused);
              if (!status.ok()) {
                fail(absl::IsNotFound(status)             ? 404
                     : absl::IsInvalidArgument(status)    ? 400
                     : absl::IsFailedPrecondition(status) ? 409
                                                          : 422,
                     std::string(status.message()));
              } else {
                response["room"] = room;
                response["mode"] = mode_str;
                response["panel"] =
                    ProjectViewKey("room", room, ProjectViewMode::kFocused);
              }
            } else {
              SwitchToEditor(EditorType::kDungeon, true);
              dungeon->add_room(room);
              dungeon->FocusRoom(room);
              if (dungeon->current_room_id() != room) {
                fail(422, "Dungeon room selection did not complete");
              }
            }
          } else {
            const auto views = GetProjectViews();
            const bool room_is_detached =
                std::any_of(views.begin(), views.end(), [](const auto& view) {
                  return view.kind == "room" && view.visible && view.detached;
                });
            const auto status = dungeon->LoadProposalForReview(path);
            if (!status.ok()) {
              fail(422, std::string(status.message()));
            } else if (!room_is_detached) {
              SwitchToEditor(EditorType::kDungeon, true);
            }
          }
        } else {
          fail(503, "Dungeon editor is unavailable");
        }
      }
    } else if (command == "panel.hide") {
      const auto id = body.at("panel").get<std::string>();
      if (!window_manager_.GetWindowDescriptor(GetCurrentSessionId(), id)) {
        fail(404, "Unknown panel ID for the active session: " + id);
      } else {
        window_manager_.CloseWindow(id);
        response["panel"] = id;
        response["panel_visible"] = window_manager_.IsWindowOpen(id);
        if (response["panel_visible"].get<bool>()) {
          fail(409, "Panel did not close");
        }
      }
    } else if (command == "panel.open") {
      const std::string id = RequireNonEmptyStringArg(body, "panel");
      const bool focus = OptionalBoolArg(body, "focus", false);
      const size_t sid = GetCurrentSessionId();
      if (!window_manager_.GetWindowDescriptor(sid, id)) {
        window_manager_.RegisterRegistryWindowContentsForSession(sid);
      }
      if (!window_manager_.GetWindowDescriptor(sid, id)) {
        fail(404, "Unknown panel ID for the active session: " + id);
      } else {
        window_manager_.OpenWindow(sid, id);
        if (id == "agent.review_boards" && agent_ui_) {
          agent_ui_->SetProjectContext(&current_project_);
        }
        if (focus && ImGui::GetCurrentContext() != nullptr) {
          const std::string title =
              window_manager_.GetWorkspaceWindowName(sid, id);
          if (!title.empty()) {
            ImGui::SetWindowFocus(title.c_str());
          }
        }
        response["panel"] = id;
        response["focus"] = focus;
        response["panel_visible"] = window_manager_.IsWindowOpen(id);
        if (!response["panel_visible"].get<bool>()) {
          fail(409, "Panel did not open");
        }
      }
    } else if (command == "editor.switch") {
      const std::string editor_name = RequireNonEmptyStringArg(body, "editor");
      const std::string lower = absl::AsciiStrToLower(editor_name);
      if (lower == "oracle") {
        SwitchToEditor(EditorType::kAgent, true);
        const size_t sid = GetCurrentSessionId();
        window_manager_.RegisterRegistryWindowContentsForSession(sid);
        nlohmann::json opened = nlohmann::json::array();
        for (const char* pid :
             {"oracle.progression_dashboard", "oracle.item_progression",
              "oracle.world_atlas", "oracle.story_event_graph",
              "oracle.validation"}) {
          if (window_manager_.GetWindowDescriptor(sid, pid)) {
            window_manager_.OpenWindow(sid, pid);
            opened.push_back(pid);
            break;
          }
        }
        response["editor"] = "Oracle";
        response["category"] = "Agent";
        response["opened_panels"] = std::move(opened);
      } else {
        const auto parsed = ParseEditorTypeFromString(editor_name);
        if (!parsed.has_value()) {
          fail(400, "Unknown editor: " + editor_name);
        } else {
          if (GetCurrentRom() && GetCurrentRom()->is_loaded() &&
              *parsed != EditorType::kPlanning &&
              *parsed != EditorType::kAgent) {
            const auto loaded = EnsureEditorAssetsLoaded(*parsed);
            if (!loaded.ok()) {
              fail(422, std::string(loaded.message()));
            }
          }
          if (response["status"] == "ok") {
            SwitchToEditor(*parsed, true);
            response["editor"] = EditorRegistry::GetEditorName(*parsed);
            response["category"] = EditorRegistry::GetEditorCategory(*parsed);
          }
        }
      }
    } else if (command == "overworld.select") {
      const int map_id = RequireStrictIntArg(body, "map_id");
      const auto tile_x = OptionalStrictIntArg(body, "tile_x");
      const auto tile_y = OptionalStrictIntArg(body, "tile_y");
      const std::string mode_str = body.value("mode", std::string("workbench"));
      const std::string placement_str =
          body.value("placement", std::string("docked"));
      if (map_id < 0 || map_id > 0xBF) {
        fail(400, "map_id must be in 0..191 (0x00..0xBF)");
      } else if (tile_x.has_value() != tile_y.has_value()) {
        fail(400, "tile_x and tile_y must be provided together");
      } else if ((mode_str != "workbench" && mode_str != "focused") ||
                 (placement_str != "docked" && placement_str != "detached")) {
        fail(400,
             "mode must be workbench or focused and placement docked or "
             "detached");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kOverworld);
        auto* editor_set = GetCurrentEditorSet();
        auto* overworld =
            editor_set ? editor_set->GetOverworldEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!overworld) {
          fail(503, "Overworld editor is unavailable");
        } else if (map_id >= overworld->DisplayedMapCount()) {
          fail(404, absl::StrFormat("Map ID %d exceeds displayed map count %d",
                                    map_id, overworld->DisplayedMapCount()));
        } else {
          if (mode_str != "focused") {
            SwitchToEditor(EditorType::kOverworld, true);
          }
          if (tile_x.has_value()) {
            const auto* ow_map = overworld->overworld().overworld_map(map_id);
            const int max_tile = (ow_map && ow_map->is_large_map()) ? 63 : 31;
            if (*tile_x < 0 || *tile_x > max_tile || *tile_y < 0 ||
                *tile_y > max_tile) {
              fail(400,
                   absl::StrFormat("tile_x/tile_y must be in 0..%d", max_tile));
            } else {
              const int world_x =
                  OverworldCanvasLayout::GridX(map_id) * 32 + *tile_x;
              const int world_y =
                  OverworldCanvasLayout::GridY(map_id) * 32 + *tile_y;
              overworld->LocateOverworldTile(map_id, world_x, world_y);
              response["tile_x"] = *tile_x;
              response["tile_y"] = *tile_y;
              response["world_x"] = world_x;
              response["world_y"] = world_y;
            }
          } else {
            overworld->JumpToMap(map_id);
          }
          if (response["status"] == "ok" && mode_str == "focused") {
            const auto status = OpenProjectView(
                "map", map_id,
                placement_str == "detached" ? ProjectViewPlacement::kDetached
                                            : ProjectViewPlacement::kDocked,
                body.value("focus", false), /*restore=*/false, std::nullopt,
                ProjectViewMode::kFocused);
            if (!status.ok()) {
              fail(absl::IsNotFound(status)             ? 404
                   : absl::IsInvalidArgument(status)    ? 400
                   : absl::IsFailedPrecondition(status) ? 409
                                                        : 422,
                   std::string(status.message()));
            } else {
              response["mode"] = mode_str;
              response["panel"] =
                  ProjectViewKey("map", map_id, ProjectViewMode::kFocused);
            }
          }
          if (response["status"] == "ok") {
            response["map_id"] = map_id;
            response["current_map_id"] = overworld->current_map_id();
          }
        }
      }
    } else if (command == "graphics.select") {
      const auto sheet_id = OptionalStrictIntArg(body, "sheet_id");
      std::string asset_id = OptionalStringArg(body, "asset_id");
      absl::StripAsciiWhitespace(&asset_id);
      const auto page = OptionalStrictIntArg(body, "page");
      if (sheet_id.has_value() == !asset_id.empty()) {
        fail(400,
             "graphics.select requires exactly one of sheet_id or asset_id");
      } else if (page.has_value() && (*page < 0 || *page > 255)) {
        fail(400, "page must be in 0..255");
      } else if (sheet_id.has_value() &&
                 (*sheet_id < 0 ||
                  *sheet_id >= static_cast<int>(zelda3::kNumGfxSheets))) {
        fail(400, absl::StrFormat("sheet_id must be in 0..%d",
                                  static_cast<int>(zelda3::kNumGfxSheets) - 1));
      } else if (sheet_id.has_value()) {
        if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
          fail(409, "No ROM loaded");
        } else {
          const auto loaded = EnsureEditorAssetsLoaded(EditorType::kGraphics);
          auto* editor_set = GetCurrentEditorSet();
          auto* graphics =
              editor_set ? editor_set->GetGraphicsEditor() : nullptr;
          if (!loaded.ok()) {
            fail(422, std::string(loaded.message()));
          } else if (!graphics) {
            fail(503, "Graphics editor is unavailable");
          } else if (!graphics->state().game_data ||
                     !graphics->state().game_data->sheet_store.HasSheet(
                         static_cast<uint16_t>(*sheet_id))) {
            fail(404,
                 absl::StrFormat("Graphics sheet %d is not loaded", *sheet_id));
          } else {
            SwitchToEditor(EditorType::kGraphics, true);
            graphics->SelectSheet(static_cast<uint16_t>(*sheet_id));
            response["sheet_id"] = *sheet_id;
            response["current_sheet_id"] = graphics->state().current_sheet_id;
          }
        }
      } else {
        if (!current_project_.project_opened()) {
          fail(409, "No project opened for custom asset lookup");
        } else {
          auto* editor_set = GetCurrentEditorSet();
          auto* graphics =
              editor_set ? editor_set->GetGraphicsEditor() : nullptr;
          if (!graphics) {
            fail(503, "Graphics editor is unavailable");
          } else {
            SwitchToEditor(EditorType::kGraphics, true);
            const auto status = graphics->OpenCustomAssetById(
                asset_id,
                page.has_value()
                    ? std::optional<size_t>(static_cast<size_t>(*page))
                    : std::nullopt,
                /*open_pixel_editor=*/true);
            if (!status.ok()) {
              fail(HttpStatusForAbsl(status), std::string(status.message()));
            } else {
              response["asset_id"] = asset_id;
              if (page.has_value())
                response["page"] = *page;
            }
          }
        }
      }
    } else if (command == "sprite.select") {
      const auto sprite_id = OptionalStrictIntArg(body, "sprite_id");
      const auto actor_id = OptionalStrictIntArg(body, "actor_id");
      if (!sprite_id.has_value() && !actor_id.has_value()) {
        fail(400, "sprite.select requires sprite_id or actor_id");
      } else if (sprite_id.has_value() && actor_id.has_value() &&
                 *sprite_id != *actor_id) {
        fail(400, "sprite_id and actor_id must match when both are provided");
      } else {
        const int target_id = sprite_id ? *sprite_id : *actor_id;
        if (target_id < 0 || target_id > 255) {
          fail(400, "sprite_id must be in 0..255");
        } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
          fail(409, "No ROM loaded");
        } else {
          const auto loaded = EnsureEditorAssetsLoaded(EditorType::kSprite);
          auto* editor_set = GetCurrentEditorSet();
          auto* sprite = editor_set ? editor_set->GetSpriteEditor() : nullptr;
          if (!loaded.ok()) {
            fail(422, std::string(loaded.message()));
          } else if (!sprite) {
            fail(503, "Sprite editor is unavailable");
          } else {
            SwitchToEditor(EditorType::kSprite, true);
            sprite->SelectDirectorySprite(target_id);
            response["sprite_id"] = target_id;
            response["selected_sprite_id"] =
                sprite->selected_directory_sprite();
          }
        }
      }
    } else if (command == "wall_kit.preview") {
      const int room_id = RequireStrictIntArg(body, "room_id");
      std::string kit_id = OptionalStringArg(body, "kit_id");
      absl::StripAsciiWhitespace(&kit_id);
      const auto profile_id = OptionalStrictIntArg(body, "profile_id");
      const bool clear = OptionalBoolArg(body, "clear", false);
      if (room_id < 0) {
        fail(400, "room_id must be >= 0");
      } else if (profile_id.has_value() &&
                 (*profile_id < 0 || *profile_id > 255)) {
        fail(400, "profile_id must be in 0..255");
      } else if (!clear && kit_id.empty() && !profile_id.has_value()) {
        fail(400,
             "wall_kit.preview requires clear=true, kit_id, or profile_id");
      } else if (!GetCurrentRom() || !GetCurrentRom()->is_loaded()) {
        fail(409, "No ROM loaded");
      } else {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
        auto* editor_set = GetCurrentEditorSet();
        auto* dungeon = editor_set ? editor_set->GetDungeonEditor() : nullptr;
        if (!loaded.ok()) {
          fail(422, std::string(loaded.message()));
        } else if (!dungeon) {
          fail(503, "Dungeon editor is unavailable");
        } else if (room_id >= dungeon->TotalRoomCount()) {
          fail(404, absl::StrFormat("Room ID %d exceeds room count %d", room_id,
                                    dungeon->TotalRoomCount()));
        } else {
          SwitchToEditor(EditorType::kDungeon, true);
          dungeon->add_room(room_id);
          dungeon->FocusRoom(room_id);
          zelda3::Room& room = dungeon->rooms()[room_id];
          if (clear) {
            zelda3::ClearWallKitPreviewFromRoom(room);
            response["cleared"] = true;
          } else if (!kit_id.empty()) {
            if (!current_project_.project_opened()) {
              fail(409, "No project opened for kit_id lookup");
            } else {
              auto manifest = core::CustomGfxManifest::Load(current_project_);
              if (!manifest.ok()) {
                fail(HttpStatusForAbsl(manifest.status()),
                     std::string(manifest.status().message()));
              } else {
                const core::CustomGfxAsset* matched = nullptr;
                for (const auto& asset : manifest->assets) {
                  if (asset.id == kit_id) {
                    matched = &asset;
                    break;
                  }
                }
                if (!matched) {
                  fail(404, "Unknown wall kit_id: " + kit_id);
                } else {
                  auto source =
                      core::LoadWallKitPreviewSource(*manifest, *matched);
                  if (!source.ok()) {
                    fail(HttpStatusForAbsl(source.status()),
                         std::string(source.status().message()));
                  } else {
                    std::optional<std::array<uint16_t, 16>> variant;
                    std::string variant_name;
                    if (!source->palette_files.empty()) {
                      variant = source->palette_files.front().words;
                      variant_name = source->palette_files.front().name;
                    }
                    zelda3::WallKitRoomPreviewRequest request;
                    request.pages = source->pages;
                    request.primary_palette_variant = variant;
                    request.variant_name = variant_name;
                    if (source->words_file.has_value()) {
                      auto words = zelda3::DungeonWallWordsFile::LoadFromFile(
                          *source->words_file);
                      if (words.ok() && words->loaded()) {
                        request.class_words_override = words->classes();
                      }
                    }
                    if (request.class_words_override.empty()) {
                      if (profile_id.has_value()) {
                        room.SetWallKitPreviewMode(
                            zelda3::Room::WallKitPreviewMode::kForcedProfile,
                            static_cast<uint8_t>(*profile_id));
                      } else {
                        room.SetWallKitPreviewMode(
                            zelda3::Room::WallKitPreviewMode::kAuto, 0);
                      }
                    }
                    (void)zelda3::ApplyWallKitPreviewToRoom(room, request);
                    response["kit_id"] = kit_id;
                    if (profile_id.has_value()) {
                      response["profile_id"] = *profile_id;
                    }
                  }
                }
              }
            }
          } else {
            zelda3::ClearWallKitPreviewFromRoom(
                room,
                static_cast<uint8_t>(
                    zelda3::Room::WallKitPreviewMode::kForcedProfile),
                static_cast<uint8_t>(*profile_id));
            response["profile_id"] = *profile_id;
          }
          if (response["status"] == "ok") {
            response["room_id"] = room_id;
            response["read_only"] = true;
            response["room_dirty"] = room.HasUnsavedChanges();
          }
        }
      }
    } else if (command == "review.publish") {
      const bool open_showcase = OptionalBoolArg(body, "open_showcase", true);
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        json card_json = body;
        card_json.erase("command");
        card_json.erase("open_showcase");
        const std::string requested_id = OptionalStringArg(body, "id");
        std::string trimmed_id = requested_id;
        absl::StripAsciiWhitespace(&trimmed_id);
        const bool auto_id = trimmed_id.empty();
        if (auto_id) {
          card_json["id"] = "pending-auto";
        }
        auto parsed = ParseAgentReviewCard(card_json.dump());
        if (!parsed.ok()) {
          fail(HttpStatusForAbsl(parsed.status(), 400),
               std::string(parsed.status().message()));
        } else {
          AgentReviewCard card = *parsed;
          if (auto_id) {
            card.id.clear();
          }
          const absl::Status wrote = WriteAgentReviewCard(*dir_or, card);
          if (!wrote.ok()) {
            fail(HttpStatusForAbsl(wrote), std::string(wrote.message()));
          } else {
            if (open_showcase && agent_ui_ &&
                window_manager_.GetSessionCount() > 0) {
              agent_ui_->SetProjectContext(&current_project_);
              agent_ui_->OpenReviewShowcase(card.id, /*force_rescan=*/true);
            }
            response["reviews_dir"] = dir_or->string();
            response["card"] = SerializeReviewCardForControl(card);
          }
        }
      }
    } else if (command == "review.list") {
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        const AgentReviewCardScan scan = ScanAgentReviewCards(*dir_or);
        json cards = nlohmann::json::array();
        for (const auto& card : scan.cards) {
          cards.push_back(SerializeReviewCardForControl(card));
        }
        json errors = nlohmann::json::array();
        for (const auto& err : scan.errors) {
          errors.push_back({{"path", err.path}, {"message", err.message}});
        }
        response["reviews_dir"] = dir_or->string();
        response["cards"] = std::move(cards);
        response["errors"] = std::move(errors);
      }
    } else if (command == "review.dismiss") {
      const std::string id = RequireNonEmptyStringArg(body, "id");
      const auto dir_or = DefaultAgentReviewsDirectory(&current_project_);
      if (!dir_or.ok()) {
        fail(HttpStatusForAbsl(dir_or.status()),
             std::string(dir_or.status().message()));
      } else {
        const absl::Status dismissed = DismissAgentReviewCard(*dir_or, id);
        if (!dismissed.ok()) {
          fail(HttpStatusForAbsl(dismissed), std::string(dismissed.message()));
        } else {
          if (window_manager_.GetSessionCount() > 0) {
            const size_t sid = GetCurrentSessionId();
            if (auto* view = dynamic_cast<ReviewBoardsView*>(
                    window_manager_.GetWindowContent(sid,
                                                     "agent.review_boards"))) {
              view->SetProjectContext(&current_project_);
              view->ForceRefresh();
            }
          }
          response["id"] = id;
          response["dismissed"] = true;
          response["reviews_dir"] = dir_or->string();
        }
      }
    } else if (command == "project.lock.yield") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Lock yield expected identity does not match the active editor");
      } else {
        const std::string lock_path =
            ResolveProjectEditorLockPath(current_project_);
        auto it = project_editor_locks_.find(lock_path);
        if (lock_path.empty() || it == project_editor_locks_.end() ||
            !it->second) {
          fail(409, "Active project does not hold an editor lock");
        } else {
          const int ttl_seconds =
              OptionalStrictIntArg(body, "ttl_seconds").value_or(120);
          std::string token;
          const auto lease_status = it->second->YieldLease(ttl_seconds, &token);
          if (!lease_status.ok()) {
            fail(HttpStatusForAbsl(lease_status),
                 std::string(lease_status.message()));
          } else {
            response["lock_path"] = lock_path;
            response["lease_token"] = token;
            response["ttl_seconds"] = ttl_seconds;
          }
        }
      }
    } else if (command == "project.lock.reacquire") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Lock reacquire expected identity does not match the active "
             "editor");
      } else {
        const std::string token = RequireNonEmptyStringArg(body, "token");
        const std::string lock_path =
            ResolveProjectEditorLockPath(current_project_);
        auto it = project_editor_locks_.find(lock_path);
        if (lock_path.empty() || it == project_editor_locks_.end() ||
            !it->second) {
          fail(409, "Active project does not hold an editor lock");
        } else {
          const auto lease_status = it->second->ReacquireLease(token);
          if (!lease_status.ok()) {
            fail(HttpStatusForAbsl(lease_status),
                 std::string(lease_status.message()));
          } else {
            response["lock_path"] = lock_path;
            response["lease_reacquired"] = true;
          }
        }
      }
    } else if (command == "project.reload") {
      if (!expected_editor_matches(body.at("expected"))) {
        fail(409,
             "Project reload expected identity does not match the active "
             "editor");
      } else if (HasPendingUnsavedSessionAction()) {
        fail(409, "Finish the pending session action before reloading");
      } else {
        const auto reload_status = ReloadProjectRom();
        if (!reload_status.ok()) {
          fail(absl::IsFailedPrecondition(reload_status) ? 409 : 422,
               std::string(reload_status.message()));
        } else {
          project_asset_watcher_.RefreshBaseline();
          if (const auto* rom = GetCurrentRom(); rom && rom->is_loaded()) {
            response["rom_sha256"] = rom_sha256(*rom);
          }
        }
      }
    } else if (command == "atlas.focus" || command == "progression.focus") {
      auto open_oracle_panel = [&](const char* panel_id, bool focus) -> bool {
        const size_t sid = GetCurrentSessionId();
        if (!window_manager_.GetWindowDescriptor(sid, panel_id)) {
          window_manager_.RegisterRegistryWindowContentsForSession(sid);
        }
        if (!window_manager_.GetWindowDescriptor(sid, panel_id)) {
          fail(404, std::string("Oracle panel is not registered: ") + panel_id);
          return false;
        }
        if (focus) {
          SwitchToEditor(EditorType::kAgent, true);
        }
        window_manager_.OpenWindow(sid, panel_id);
        if (focus && ImGui::GetCurrentContext() != nullptr) {
          const std::string title =
              window_manager_.GetWorkspaceWindowName(sid, panel_id);
          if (!title.empty()) {
            ImGui::SetWindowFocus(title.c_str());
          }
        }
        response["panel_id"] = panel_id;
        response["focus"] = focus;
        response["panel_visible"] = window_manager_.IsWindowOpen(panel_id);
        return true;
      };
      const bool focus = OptionalBoolArg(body, "focus", false);
      const std::string beat_id = OptionalStringArg(body, "beat_id");
      if (command == "atlas.focus") {
        const auto map_id = OptionalStrictIntArg(body, "map_id");
        const auto area_id = OptionalStrictIntArg(body, "area_id");
        const auto room_id = OptionalStrictIntArg(body, "room_id");
        const std::string pin_id = OptionalStringArg(body, "pin_id");
        const std::string world = OptionalStringArg(body, "world");
        const std::string label = OptionalStringArg(body, "label");
        const std::optional<int> target_map =
            map_id.has_value() ? map_id : area_id;
        if (map_id.has_value() && area_id.has_value() && *map_id != *area_id) {
          fail(400, "map_id and area_id must match when both are provided");
        } else if (open_oracle_panel("oracle.world_atlas", focus)) {
          AtlasFocusRequest req;
          req.beat_id = beat_id;
          req.label = label;
          if (target_map.has_value()) {
            req.kind = AtlasFocusRequest::Kind::kOverworldMap;
            req.numeric_id = *target_map;
          } else if (room_id.has_value()) {
            req.kind = AtlasFocusRequest::Kind::kDungeonRoom;
            req.numeric_id = *room_id;
          } else if (!pin_id.empty()) {
            req.kind = AtlasFocusRequest::Kind::kPin;
            req.pin_id = pin_id;
          } else if (!world.empty()) {
            req.kind = AtlasFocusRequest::Kind::kWorld;
            req.world = absl::AsciiStrToLower(world);
          } else if (!beat_id.empty()) {
            req.kind = AtlasFocusRequest::Kind::kBeatFilter;
          }
          if (req.kind != AtlasFocusRequest::Kind::kNone) {
            OracleAtlasBridge::Get().RequestAtlasFocus(std::move(req));
          }
          if (target_map.has_value())
            response["map_id"] = *target_map;
          if (room_id.has_value())
            response["room_id"] = *room_id;
          if (!pin_id.empty())
            response["pin_id"] = pin_id;
          if (!beat_id.empty())
            response["beat_id"] = beat_id;
          if (!world.empty())
            response["world"] = absl::AsciiStrToLower(world);
        }
      } else {
        const std::string item_id = OptionalStringArg(body, "item_id");
        if (open_oracle_panel("oracle.item_progression", focus)) {
          if (!item_id.empty() || !beat_id.empty()) {
            ProgressionFocusRequest req;
            req.item_id = item_id;
            req.beat_id = beat_id;
            OracleAtlasBridge::Get().RequestProgressionFocus(std::move(req));
          }
          if (!item_id.empty())
            response["item_id"] = item_id;
          if (!beat_id.empty())
            response["beat_id"] = beat_id;
        }
      }
    } else {
      fail(400, "Unknown editor command: " + command);
    }
  } catch (const std::exception& error) {
    fail(400, error.what());
  }
  // Report the state after completion or rejection, never the requested path.
  json state;
  state["pid"] = pid;
  state["project_path"] = current_project_.filepath;
  state["session_id"] = GetCurrentSessionId();
  state["session_count"] =
      session_coordinator_ ? session_coordinator_->GetTotalSessionCount() : 0;
  state["sessions"] = json::array();
  if (session_coordinator_) {
    for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      const auto* project =
          IsCurrentProjectContextOwnedBySession(session->session_id())
              ? &current_project_
          : session->project_context.has_value() ? &*session->project_context
                                                 : nullptr;
      json item = {{"session_id", session->session_id()},
                   {"active", i == GetCurrentSessionIndex()},
                   {"loaded", session->rom.is_loaded()},
                   {"project_path", project ? project->filepath : ""},
                   {"rom_dirty", session->rom.dirty()},
                   {"unsaved", SessionHasPendingUnsavedWork(i)}};
      item["rom_path"] = session->rom.is_loaded()
                             ? json(session->rom.filename())
                             : json(nullptr);
      state["sessions"].push_back(std::move(item));
    }
  }
  state["unsaved"] = HasAnySessionPendingUnsavedWork();
  state["unsaved_detail"] = DescribeAllPendingUnsavedWork();
  state["pending_action"] = HasPendingUnsavedSessionAction();
  if (auto* rom = GetCurrentRom(); rom && rom->is_loaded()) {
    state["rom_path"] = rom->filename();
    state["rom_title"] = rom->title();
    state["rom_size"] = rom->size();
    state["rom_dirty"] = rom->dirty();
    state["rom_sha256"] = rom_sha256(*rom);
  } else {
    state["rom_path"] = nullptr;
    state["rom_sha256"] = nullptr;
  }
  state["room"] = nullptr;
  state["proposal_path"] = nullptr;
  if (auto* editors = GetCurrentEditorSet()) {
    if (auto* dungeon =
            editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
      state["room"] = dungeon->current_room_id();
      state["proposal_path"] = dungeon->proposal_review_path();
    }
  }
  const auto workflow_json = [](const ProjectWorkflowStatus& workflow) {
    return json{{"state", ProjectWorkflowStateName(workflow.state)},
                {"summary", workflow.summary},
                {"detail", workflow.detail},
                {"can_cancel", workflow.can_cancel}};
  };
  state["workflow"] = {
      {"presentation_only", true},
      {"build",
       workflow_json(ContentRegistry::Context::build_workflow_status())},
      {"run", workflow_json(ContentRegistry::Context::run_workflow_status())}};
  state["build_attempt"] = nullptr;
  if (const auto attempt = project_manager_.GetBuildStatusForOwner(
          GetCurrentSessionId(), current_project_.filepath)) {
    const char* terminal = "running";
    if (attempt->terminal_state == ProjectBuildTerminalState::kSucceeded)
      terminal = "success";
    else if (attempt->terminal_state == ProjectBuildTerminalState::kFailed)
      terminal = "failure";
    else if (attempt->terminal_state == ProjectBuildTerminalState::kCancelled)
      terminal = "cancelled";
    state["build_attempt"] = {
        {"attempt_id", attempt->attempt_id},
        {"session_id", attempt->origin.session_id},
        {"project_path", attempt->origin.project_descriptor_path},
        {"state", terminal},
        {"run_eligible", attempt->run_eligible},
        {"output_path", attempt->output_path},
        {"output_sha256", attempt->output_sha256},
        {"detail", std::string(attempt->process_status.message())}};
  }
  state["visible_panels"] = json::array();
  state["workspace_views"] = json::array();
  for (const auto& view : GetProjectViews()) {
    const char* placement = !view.platform_window_id ? "pending"
                            : view.detached          ? "detached"
                            : view.dock_id           ? "docked"
                                                     : "floating";
    state["workspace_views"].push_back(
        {{"kind", view.kind},
         {"id", view.id},
         {"key", view.key},
         {"mode",
          view.mode == ProjectViewMode::kFocused ? "focused" : "workbench"},
         {"panel", view.panel},
         {"title", view.title},
         {"visible", view.visible},
         {"placement", placement},
         {"dock_id", view.dock_id},
         {"platform_window_id", view.platform_window_id}});
  }
  for (const auto& id :
       window_manager_.GetWindowsInSession(GetCurrentSessionId())) {
    if (window_manager_.IsWindowOpen(id)) {
      state["visible_panels"].push_back(id);
    }
  }
  {
    const std::string lock_path =
        ResolveProjectEditorLockPath(current_project_);
    auto it = project_editor_locks_.find(lock_path);
    state["project_lock_lease_active"] =
        (!lock_path.empty() && it != project_editor_locks_.end() &&
         it->second != nullptr && it->second->IsLeaseActive());
  }
  const auto snapshot_to_json = [](const EditorContextSnapshot& snap) {
    json metadata = json::object();
    for (const auto& entry : snap.metadata) {
      metadata[entry.id] = entry.value;
    }
    return json{{"title", snap.title},
                {"subtitle", snap.subtitle},
                {"has_pending_changes", snap.has_pending_changes},
                {"pending_label", snap.pending_label},
                {"metadata", std::move(metadata)}};
  };
  if (auto* editors = GetCurrentEditorSet()) {
    if (auto* graphics = editors->GetExistingEditor(EditorType::kGraphics)) {
      state["graphics"] = snapshot_to_json(graphics->BuildContextSnapshot());
    }
    if (auto* sprite = editors->GetExistingEditor(EditorType::kSprite)) {
      state["sprite"] = snapshot_to_json(sprite->BuildContextSnapshot());
    }
  }
  response["state"] = std::move(state);
  return response.dump();
#else
  return R"({"status":"error","http_status":503,"error":"JSON support unavailable"})";
#endif
}

bool EditorManager::ActivateExistingSessionForOpen(
    const std::string& filename) {
  if (!session_coordinator_ || filename.empty() ||
      pending_project_open_transition_ ||
      project_manager_.IsPendingRomSelection()) {
    return false;
  }
  const bool is_project = absl::EndsWith(filename, ".yaze") ||
                          absl::EndsWith(filename, ".zsproj") ||
                          absl::EndsWith(filename, ".yazeproj");
  const size_t count = session_coordinator_->GetTotalSessionCount();
  // Prefer the active owner if an older app left duplicate sessions behind.
  for (size_t step = 0; step < count; ++step) {
    const size_t index = (GetCurrentSessionIndex() + step) % count;
    auto* session =
        static_cast<RomSession*>(session_coordinator_->GetSession(index));
    if (!session || !session->rom.is_loaded()) {
      continue;
    }
    bool matches = false;
    if (is_project) {
      const auto* project =
          IsCurrentProjectContextOwnedBySession(session->session_id())
              ? &current_project_
          : session->project_context.has_value() ? &*session->project_context
                                                 : nullptr;
      matches = project && project->project_opened() &&
                SessionCoordinator::PathsReferToSameBackingFile(
                    filename, project->filepath);
    } else {
      matches = SessionCoordinator::PathsReferToSameBackingFile(
                    filename, session->filepath) ||
                SessionCoordinator::PathsReferToSameBackingFile(
                    filename, session->rom.filename());
    }
    if (matches) {
      // Reuse the loaded buffers and editor drafts. Switching away from another
      // dirty session still follows the ordinary unsaved-work guard.
      SwitchToSession(index);
      return true;
    }
  }
  return false;
}

absl::Status EditorManager::OpenRomOrProject(const std::string& filename,
                                             LoadOptionsPrompt prompt) {
  if (IsProposalDocumentPath(filename))
    return OpenRomOrProjectInternal(filename, true, prompt);
  if (ActivateExistingSessionForOpen(filename)) {
    return absl::OkStatus();
  }
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kOpenRomOrProjectPath,
           GetCurrentSessionId(), SIZE_MAX, filename, prompt})) {
    return absl::OkStatus();
  }

  return OpenRomOrProjectInternal(filename, /*allow_dialogs=*/true, prompt);
}

absl::Status EditorManager::LoadRawRomForOpen(const std::string& filename,
                                              Rom* rom) {
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(rom, filename));
  // Runs before the ROM replaces anything, so a refused build output leaves
  // the open sessions as they were.
  return rom_lifecycle_.CheckRomOpenPolicy(rom);
}

void EditorManager::RecordRawRomOpen(const std::string& filename) {
  auto& manager = project::RecentFilesManager::GetInstance();
  manager.AddFile(filename);
  manager.Save();
}

absl::Status EditorManager::OpenRomOrProjectInternal(
    const std::string& filename, bool allow_dialogs, LoadOptionsPrompt prompt) {
  LOG_INFO("EditorManager", "OpenRomOrProject called with: '%s'",
           filename.c_str());
  if (filename.empty()) {
    LOG_INFO("EditorManager", "Empty filename provided, skipping load.");
    return absl::OkStatus();
  }
  if (IsProposalDocumentPath(filename)) {
    if (!proposal_inbox_ || pending_project_open_transition_ ||
        project_manager_.IsPendingRomSelection() ||
        HasPendingUnsavedSessionAction())
      return absl::FailedPreconditionError(
          "Finish the pending project action before opening a proposal.");
    const bool owns =
        IsCurrentProjectContextOwnedBySession(GetCurrentSessionId());
    ASSIGN_OR_RETURN(
        auto link,
        ResolveProposalDocument(filename, owns ? &current_project_ : nullptr));
    if (!owns || !SessionCoordinator::PathsReferToSameBackingFile(
                     current_project_.filepath, link.project)) {
      CaptureActiveProjectEditingState();
      if (SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
        return absl::FailedPreconditionError(
            "Save your edits or switch to the proposal's project before "
            "opening this link.");
      RETURN_IF_ERROR(OpenRomOrProjectInternal(link.project, false,
                                               LoadOptionsPrompt::kNoPrompt));
    }
    if (!IsCurrentProjectContextOwnedBySession(GetCurrentSessionId()) ||
        !SessionCoordinator::PathsReferToSameBackingFile(
            current_project_.filepath, link.project))
      return absl::FailedPreconditionError(
          "The proposal's project could not be activated.");
    OpenProposalInbox();
    return proposal_inbox_->SelectRevision(link.entry);
  }
  if (ActivateExistingSessionForOpen(filename)) {
    return absl::OkStatus();
  }

#ifdef __EMSCRIPTEN__
  // Start loading indicator early for WASM builds
  auto loading_handle =
      app::platform::WasmLoadingManager::BeginLoading("Loading ROM");
  app::platform::WasmLoadingManager::UpdateMessage(loading_handle,
                                                   "Reading ROM file...");
  // RAII guard to ensure loading indicator is closed even on early return
  struct LoadingGuard {
    app::platform::WasmLoadingManager::LoadingHandle handle;
    bool dismissed = false;
    ~LoadingGuard() {
      if (!dismissed)
        app::platform::WasmLoadingManager::EndLoading(handle);
    }
    void dismiss() { dismissed = true; }
  } loading_guard{loading_handle};
#endif

  if (absl::EndsWith(filename, ".yaze") ||
      absl::EndsWith(filename, ".zsproj") ||
      absl::EndsWith(filename, ".yazeproj")) {
    staged_project_open_attention_.reset();
    pending_project_open_attention_.reset();
    if (popup_manager_) {
      popup_manager_->Hide(PopupID::kProjectNeedsAttention);
    }
    // Parse first so a failed project open cannot destroy the active session's
    // working context. Detach only when the incoming project is ready.
    project::YazeProject incoming_project;
    RETURN_IF_ERROR(incoming_project.Open(filename));
    if (!incoming_project.rom_filename.empty()) {
      RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
          incoming_project.rom_filename));
    }
    const std::optional<size_t> previous_session_id =
        active_project_context_session_id_;
    pending_project_open_transition_ = true;
    pending_project_open_previous_session_id_ = previous_session_id;
    current_project_open_target_path_ = filename;
    current_project_open_prompt_ = prompt;
    DetachActiveProjectContext();
    current_project_ = std::move(incoming_project);
    SyncLayoutScopeFromCurrentProject();
    RefreshHackWorkflowBackend();

    // Automation cannot fall back to a file dialog for a missing/invalid ROM.
    auto project_status = LoadProjectWithRom(allow_dialogs);
    current_project_open_target_path_.clear();
    if (!project_status.ok()) {
      RestoreProjectContextAfterFailedOpen(previous_session_id);
      if (staged_project_open_attention_.has_value()) {
        pending_project_open_attention_ =
            std::move(staged_project_open_attention_);
        staged_project_open_attention_.reset();
        if (popup_manager_) {
          popup_manager_->Show(PopupID::kProjectNeedsAttention);
        }
        return absl::OkStatus();
      }
    }
    return project_status;
  } else {
#ifdef __EMSCRIPTEN__
    app::platform::WasmLoadingManager::UpdateProgress(loading_handle, 0.05f);
    app::platform::WasmLoadingManager::UpdateMessage(loading_handle,
                                                     "Loading ROM data...");
#endif
    Rom temp_rom;
    RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(filename));
    RETURN_IF_ERROR(LoadRawRomForOpen(filename, &temp_rom));

    const std::optional<size_t> previous_session_id =
        active_project_context_session_id_;
    const size_t previous_session_count =
        session_coordinator_->GetTotalSessionCount();
    auto session_or = session_coordinator_->CreateSessionFromRom(
        std::move(temp_rom), filename);
    if (!session_or.ok()) {
      return session_or.status();
    }
    RomSession* session = *session_or;

    ConfigureEditorDependencies(GetCurrentEditorSet(), GetCurrentRom(),
                                GetCurrentSessionId());
    RestoreCurrentRomIdentity();

    // Apply project feature flags to both session and global singleton
    session->feature_flags = current_project_.feature_flags;
    core::FeatureFlags::get() = current_project_.feature_flags;
    CaptureActiveProjectContext();
    // A choice remembered for this file applies to prompted and unprompted
    // opens alike, and has to be live before assets load.
    const bool remembered_load_options = allow_dialogs &&
                                         ui_coordinator_ != nullptr &&
                                         ApplyRememberedRomLoadChoice();
    // Ask only when nothing is remembered and no project owns the flags.
    const bool ask_for_load_options =
        prompt != LoadOptionsPrompt::kNoPrompt && allow_dialogs &&
        ui_coordinator_ != nullptr && !remembered_load_options &&
        !current_project_.project_opened();

    // Keep ResourceLabelProvider in sync with the active ROM session before
    // editors register room/sprite labels.
    RefreshResourceLabelProvider();

    // Update test manager with current ROM for ROM-dependent tests (only when
    // tests are enabled)
#ifdef YAZE_ENABLE_TESTING
    LOG_DEBUG("EditorManager", "Setting ROM in TestManager - %p ('%s')",
              (void*)GetCurrentRom(),
              GetCurrentRom() ? GetCurrentRom()->title().c_str() : "null");
    test::TestManager::Get().SetCurrentRom(GetCurrentRom());
#endif

    if (auto* editor_set = GetCurrentEditorSet();
        editor_set && !current_project_.code_folder.empty()) {
      const std::string absolute_code_folder =
          current_project_.GetAbsolutePath(current_project_.code_folder);
      // iOS: avoid blocking the main thread during project open / scene updates.
      // Large iCloud-backed projects can trigger watchdog termination if we
      // eagerly enumerate folders here.
#if !(defined(__APPLE__) && TARGET_OS_IOS == 1)
      editor_set->OpenAssemblyFolder(absolute_code_folder);
#endif
      // Also set the sidebar file browser path (refresh happens during UI draw).
      window_manager_.SetFileBrowserPath("Assembly", absolute_code_folder);
    }

#ifdef __EMSCRIPTEN__
    app::platform::WasmLoadingManager::UpdateProgress(loading_handle, 0.10f);
    app::platform::WasmLoadingManager::UpdateMessage(loading_handle,
                                                     "Initializing editors...");
    // Pass the loading handle to LoadAssets and dismiss our guard
    // LoadAssets will manage closing the indicator when done
    loading_guard.dismiss();
    auto asset_status = LoadAssetsForMode(loading_handle);
#else
    auto asset_status = LoadAssetsForMode();
#endif
    if (!asset_status.ok()) {
      auto rollback_status =
          DiscardProvisionalSessionCreatedSince(previous_session_count);
      RestoreProjectContextAfterFailedOpen(previous_session_id);
      if (!rollback_status.ok()) {
        return absl::InternalError(
            absl::StrFormat("%s; session rollback failed: %s",
                            asset_status.message(), rollback_status.message()));
      }
      return asset_status;
    }

    // Interactive opens (Recent Files, the WASM drop) record the ROM the way
    // File > Open ROM does, once the open has succeeded. kNoPrompt callers
    // are scripts, automation, and project creation; they leave the list, and
    // so do backup copies.
    if (prompt == LoadOptionsPrompt::kAsk && allow_dialogs) {
      RecordRawRomOpen(filename);
    }
    FinishRawRomOpen(remembered_load_options, ask_for_load_options);
    MaybeEmitZScreamRomLoadHints();
  }
  return absl::OkStatus();
}

absl::Status EditorManager::CreateNewProject(const std::string& template_name) {
  if (HasAnySessionPendingUnsavedWork()) {
    return absl::FailedPreconditionError(
        "Save or discard pending session work before creating a project");
  }

  if (!ui_coordinator_) {
    return absl::FailedPreconditionError(
        "Project creation dialog is not available");
  }
  ui_coordinator_->OpenNewProjectDialog(
      template_name.empty() ? "Vanilla ROM Hack" : template_name);
  return absl::OkStatus();
}

absl::Status EditorManager::CreateNewProjectFromRom(
    const std::string& template_name, const std::string& rom_path,
    const std::string& project_name, const std::string& project_path) {
  if (rom_path.empty() || project_name.empty()) {
    return absl::InvalidArgumentError("ROM path and project name are required");
  }
  if (absl::EndsWith(rom_path, ".yaze") ||
      absl::EndsWith(rom_path, ".yazeproj") ||
      absl::EndsWith(rom_path, ".zsproj")) {
    return absl::InvalidArgumentError(
        "New projects require a ROM file, not a project descriptor");
  }
  if (HasAnySessionPendingUnsavedWork()) {
    return absl::FailedPreconditionError(
        "Save or discard pending session work before creating a project");
  }

  auto* reusable_session = session_coordinator_
                               ? session_coordinator_->GetActiveRomSession()
                               : nullptr;
  const bool reuse_active_raw_session =
      reusable_session && reusable_session->rom.is_loaded() &&
      SessionCoordinator::PathsReferToSameBackingFile(
          rom_path, reusable_session->rom.filename()) &&
      (!current_project_.project_opened() ||
       project_manager_.IsPendingRomSelection());
  const std::optional<size_t> previous_session_id =
      active_project_context_session_id_;
  const size_t previous_session_count =
      session_coordinator_ ? session_coordinator_->GetTotalSessionCount() : 0;
  RETURN_IF_ERROR(project_manager_.CreateNewProject(template_name));
  auto rom_status = project_manager_.SetProjectRom(rom_path);
  if (!rom_status.ok()) {
    project_manager_.CancelPendingProject();
    return rom_status;
  }
  auto target_status = project_manager_.ValidateProjectCreationTarget(
      project_name, project_path);
  if (!target_status.ok()) {
    project_manager_.CancelPendingProject();
    return target_status;
  }

  if (reuse_active_raw_session) {
    return FinalizeNewProject(project_name, project_path);
  }

  DetachActiveProjectContext();
  current_project_ = project_manager_.GetCurrentProject();
  SyncLayoutScopeFromCurrentProject();

  // The new project, not the load options dialog, owns the flags.
  auto open_status = OpenRomOrProjectInternal(rom_path, /*allow_dialogs=*/true,
                                              LoadOptionsPrompt::kNoPrompt);
  if (!open_status.ok()) {
    project_manager_.CancelPendingProject();
    RestoreProjectContextAfterFailedOpen(previous_session_id);
    return open_status;
  }

  auto finalize_status = FinalizeNewProject(project_name, project_path);
  if (!finalize_status.ok()) {
    auto rollback_status =
        DiscardProvisionalSessionCreatedSince(previous_session_count);
    RestoreProjectContextAfterFailedOpen(previous_session_id);
    if (!rollback_status.ok()) {
      return absl::InternalError(absl::StrFormat(
          "%s; session rollback failed: %s", finalize_status.message(),
          rollback_status.message()));
    }
  }
  return finalize_status;
}

absl::Status EditorManager::FinalizeNewProject(
    const std::string& project_name, const std::string& project_path) {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded()) {
    return absl::FailedPreconditionError(
        "Load a ROM before finalizing the project");
  }

  // The ROM-load-options dialog can create a project directly from an
  // already-open raw ROM. Start from a clean shell in that path rather than
  // reusing ProjectManager state left by an earlier project/import.
  const bool created_project_shell = !project_manager_.IsPendingRomSelection();
  if (created_project_shell) {
    RETURN_IF_ERROR(project_manager_.CreateNewProject());
  }

  auto project_rom_status =
      project_manager_.SetProjectRom(session->rom.filename());
  if (!project_rom_status.ok()) {
    project_manager_.CancelPendingProject();
    return project_rom_status;
  }
  auto& pending_project = project_manager_.GetCurrentProject();
  if (created_project_shell) {
    // ROM-load options apply their selected flags directly to the raw session.
    // Guided creation already configured the pending template, including when
    // it reuses an existing raw-ROM session.
    pending_project.feature_flags = session->feature_flags;
  }
  pending_project.workspace_settings.font_global_scale =
      user_settings_.prefs().font_global_scale;
  pending_project.workspace_settings.autosave_enabled =
      user_settings_.prefs().autosave_enabled;
  pending_project.workspace_settings.autosave_interval_secs =
      user_settings_.prefs().autosave_interval;
  pending_project.workspace_settings.backup_on_save =
      user_settings_.prefs().backup_before_save;

  auto finalize_status =
      project_manager_.FinalizeProjectCreation(project_name, project_path);
  if (!finalize_status.ok()) {
    project_manager_.CancelPendingProject();
    return finalize_status;
  }

  current_project_ = project_manager_.GetCurrentProject();
  BindProjectContextToSession(session, current_project_);
  session->project_dirty = false;
  active_project_context_session_id_ = session->session_id();
  runtime_feature_flags_session_id_ = session->session_id();
  RestoreProjectContextForSession(session);
  if (version_manager_) {
    // Creating a project never creates a Git repository; the Initialize Git
    // action in Project Management is the opt-in. Adopt one that exists.
    version_manager_->AdoptExistingRepository();
    current_project_.git_repository = session->project_context->git_repository;
    BindProjectContextToSession(session, current_project_);
  }
  RebaseCleanProjectFileDraft(current_project_.filepath);
  ApplyCurrentProjectRuntimeContext();
  CaptureActiveProjectContext();
  return absl::OkStatus();
}

absl::Status EditorManager::OpenProject() {
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kOpenProjectDialog,
           GetCurrentSessionId()})) {
    return absl::OkStatus();
  }

  return OpenProjectInternal();
}

absl::Status EditorManager::OpenProjectInternal() {
  auto open_project_from_path =
      [this](const std::string& file_path) -> absl::Status {
    if (file_path.empty()) {
      return absl::OkStatus();
    }
    if (ActivateExistingSessionForOpen(file_path)) {
      return absl::OkStatus();
    }

    project::YazeProject new_project;
    RETURN_IF_ERROR(new_project.Open(file_path));

    if (!new_project.rom_filename.empty()) {
      RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
          new_project.rom_filename));
    }

    // Validate project
    auto validation_status = new_project.Validate();
    if (!validation_status.ok()) {
      toast_manager_.Show(absl::StrFormat("Project validation failed: %s",
                                          validation_status.message()),
                          editor::ToastType::kWarning, 5.0f);

      // Ask user if they want to repair
      popup_manager_->Show("Project Repair");
    }

    staged_project_open_attention_.reset();
    pending_project_open_attention_.reset();
    if (popup_manager_) {
      popup_manager_->Hide(PopupID::kProjectNeedsAttention);
    }
    const std::optional<size_t> previous_session_id =
        active_project_context_session_id_;
    pending_project_open_transition_ = true;
    pending_project_open_previous_session_id_ = previous_session_id;
    current_project_open_target_path_ = file_path;
    current_project_open_prompt_ = LoadOptionsPrompt::kNoPrompt;
    DetachActiveProjectContext();
    current_project_ = std::move(new_project);
    SyncLayoutScopeFromCurrentProject();

    auto project_status = LoadProjectWithRom();
    current_project_open_target_path_.clear();
    if (!project_status.ok()) {
      RestoreProjectContextAfterFailedOpen(previous_session_id);
      if (staged_project_open_attention_.has_value()) {
        pending_project_open_attention_ =
            std::move(staged_project_open_attention_);
        staged_project_open_attention_.reset();
        if (popup_manager_) {
          popup_manager_->Show(PopupID::kProjectNeedsAttention);
        }
        return absl::OkStatus();
      }
    }
    return project_status;
  };

#if defined(__APPLE__) && TARGET_OS_IOS == 1
  // On iOS, route project selection through the SwiftUI overlay document picker
  // so we get open-in-place + security-scoped access for iCloud Drive bundles.
  platform::ios::PostOverlayCommand("open_project");
  return absl::OkStatus();
#else
  auto file_path = util::FileDialogWrapper::ShowOpenFileDialog();
  return open_project_from_path(file_path);
#endif
}

absl::Status EditorManager::ValidateProjectRomSelection(
    const std::string& rom_path) {
  RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(rom_path));

  Rom candidate_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&candidate_rom, rom_path));
  RETURN_IF_ERROR(rom_lifecycle_.CheckRomOpenPolicy(&candidate_rom));

  pending_project_rom_selection_ = PendingProjectRomSelection{
      .previous_path = current_project_.rom_filename,
      .candidate_path = rom_path,
  };
  return absl::OkStatus();
}

absl::Status EditorManager::SwapProjectRom(
    const std::string& rom_path,
    const std::optional<std::string>& expected_sha256) {
  if (rom_path.empty()) {
    return absl::InvalidArgumentError("ROM path cannot be empty");
  }
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded() ||
      !current_project_.project_opened()) {
    return absl::FailedPreconditionError("No active project ROM session");
  }
  if (SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
      session->editors.HasPendingProjectDraftChanges()) {
    return absl::FailedPreconditionError(
        "Save or discard ROM or project edits before swapping the project ROM");
  }
  CaptureActiveProjectEditingState();
  if (session->project_file_editor_state.initialized &&
      session->project_file_editor_state.modified &&
      ProjectFileDraftTargetsCurrentProject()) {
    return absl::FailedPreconditionError(
        "Preserve the raw project-file draft before swapping ROMs");
  }

  RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
      rom_path, session->session_id()));
  Rom replacement_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&replacement_rom, rom_path));
  // Bind approval to the bytes that will replace the session, not a separate
  // file read that could change before LoadRom. Reject before descriptor Save.
  if (expected_sha256 &&
      *expected_sha256 !=
          core::ComputeSourceArtifactSha256(std::string_view(
              reinterpret_cast<const char*>(replacement_rom.data()),
              replacement_rom.size()))) {
    return absl::AbortedError("Loaded candidate ROM SHA256 does not match");
  }

  // Save As deliberately leaves the project's collision source untouched.
  // Refuse an incompatible copy before saving the descriptor or rebuilding
  // live editor models: otherwise neither normal Save nor Build can repair
  // the newly mismatched pair. Rebinding never publishes source changes.
  if (!current_project_.custom_collision_json.empty()) {
    RETURN_IF_ERROR(ValidateRomCollisionSourceBinding(
        &replacement_rom, current_project_.GetAbsolutePath(
                              current_project_.custom_collision_json)));
  }
  RETURN_IF_ERROR(rom_lifecycle_.CheckRomRebindPolicy(&replacement_rom));

  std::string replacement_path = rom_path;
  if (current_project_.rom_metadata.write_policy !=
          project::RomWritePolicy::kAllow &&
      current_project_.hack_manifest.loaded() &&
      !current_project_.hack_manifest.build_pipeline().dev_rom.empty()) {
    // The policy proved this is the manifest's exact backing file. Bind its
    // canonical path so an accepted alias cannot later fail the write policy
    // or be replaced as a separate file by the atomic ROM save.
    std::error_code ec;
    const auto development_path = std::filesystem::canonical(
        current_project_.GetAbsolutePath(
            current_project_.hack_manifest.build_pipeline().dev_rom),
        ec);
    if (ec) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Cannot resolve the manifest development ROM before rebinding: %s",
          ec.message()));
    }
    replacement_path = development_path.string();
    replacement_rom.set_filename(replacement_path);
  }

  const std::string old_rom_path = current_project_.rom_filename;
  current_project_.rom_filename = replacement_path;
  auto save_status = current_project_.Save();
  if (!save_status.ok()) {
    current_project_.rom_filename = old_rom_path;
    return save_status;
  }

  BindProjectContextToSession(session, current_project_);
  auto replace_status =
      ReplaceActiveSessionRom(std::move(replacement_rom), replacement_path);
  if (!replace_status.ok()) {
    current_project_.rom_filename = old_rom_path;
    auto rollback_status = current_project_.Save();
    BindProjectContextToSession(session, current_project_);
    ApplyCurrentProjectRuntimeContext();
    if (!rollback_status.ok()) {
      return absl::InternalError(absl::StrFormat(
          "ROM swap failed (%s) and restoring the project descriptor failed "
          "(%s)",
          replace_status.message(), rollback_status.message()));
    }
    return replace_status;
  }
  session->project_dirty = false;
  if (project_management_panel_) {
    project_management_panel_->SetProjectDirty(false);
  }
  RebaseCleanProjectFileDraft(current_project_.filepath);
  CaptureActiveProjectContext();
  return absl::OkStatus();
}

absl::Status EditorManager::ReloadProjectRom() {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded() ||
      !current_project_.project_opened() ||
      current_project_.rom_filename.empty()) {
    return absl::FailedPreconditionError("No active project ROM to reload");
  }
  if (SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
      session->editors.HasPendingProjectDraftChanges() ||
      session->project_dirty) {
    return absl::FailedPreconditionError(
        "Save or discard ROM or project edits before reloading from disk");
  }

  RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
      current_project_.rom_filename, session->session_id()));
  Rom replacement_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&replacement_rom,
                                            current_project_.rom_filename));
  AdmitProjectSessionPageTile16(*session, &replacement_rom);
  RETURN_IF_ERROR(rom_lifecycle_.CheckRomOpenPolicy(&replacement_rom));

  std::optional<project::YazeProject> previous_project_context;
  std::string adopted_rom_hash;
  std::string adopted_rom_sha1;
  std::string adopted_spec_sha1;
  if (current_project_.rom_metadata.adopt_hash_on_open) {
    project::YazeProject candidate = current_project_;
    const auto hashes = util::ComputeRomIdentityHashes(replacement_rom.data(),
                                                       replacement_rom.size());
    const std::string record = project::RomHashToRecordOnOpen(
        candidate.rom_metadata.expected_hash, hashes.sha1, hashes.crc32);
    if (!record.empty() && record != candidate.rom_metadata.expected_hash) {
      adopted_rom_hash = record;
      candidate.rom_metadata.expected_hash = record;
    }
    if (!hashes.sha1.empty()) {
      adopted_rom_sha1 = hashes.sha1;
    }
    if (core::GfxSheetSource::Selected(candidate)) {
      auto spec_info = core::GfxSheetSource::InspectSpecSha1Mismatch(candidate);
      if (spec_info.has_value()) {
        if (!spec_info->spec_valid) {
          return absl::FailedPreconditionError(
              spec_info->validation_error.empty()
                  ? "Updated graphics spec on disk is invalid"
                  : spec_info->validation_error);
        }
        adopted_spec_sha1 = spec_info->on_disk_sha1;
        candidate.graphics_sheets.source_spec_sha1 = adopted_spec_sha1;
      }
    }
    if (candidate.hack_manifest.graphics_sheet_layout().pointer_layout ||
        core::GfxSheetSource::Selected(candidate)) {
      RETURN_IF_ERROR(
          core::ResolveGfxSheetLayout(replacement_rom, candidate).status());
      if (core::GfxSheetSource::Selected(candidate)) {
        RETURN_IF_ERROR(core::GfxSheetSource::Load(candidate).status());
      }
    }
    if (!adopted_rom_hash.empty() || !adopted_spec_sha1.empty()) {
      previous_project_context = session->project_context;
      session->project_context = candidate;
    }
  }

  auto replace_status = ReplaceActiveSessionRom(std::move(replacement_rom),
                                                current_project_.rom_filename);
  if (!replace_status.ok()) {
    if (previous_project_context.has_value()) {
      if (auto* rollback_session =
              session_coordinator_->GetActiveRomSession()) {
        rollback_session->project_context = *previous_project_context;
      }
    }
    return replace_status;
  }

  if (!adopted_rom_hash.empty() || !adopted_spec_sha1.empty()) {
    if (!current_project_.filepath.empty() &&
        !current_project_.CheckDescriptorUnchangedOnDisk().ok()) {
      (void)current_project_.RefreshDescriptorBaselineFromDisk();
    }
    if (!adopted_rom_hash.empty()) {
      if (!current_project_.filepath.empty() &&
          current_project_.format == project::ProjectFormat::kYazeNative &&
          std::filesystem::exists(current_project_.filepath)) {
        auto st = current_project_.UpdateDescriptorKeyOnDisk(
            "rom", "expected_hash", adopted_rom_hash);
        if (st.ok()) {
          current_project_.rom_metadata.expected_hash = adopted_rom_hash;
        } else {
          LOG_WARN("EditorManager",
                   "Reload ROM expected_hash update skipped: %s",
                   std::string(st.message()).c_str());
        }
      } else {
        current_project_.rom_metadata.expected_hash = adopted_rom_hash;
        (void)current_project_.Save();
      }
    }
    if (!adopted_spec_sha1.empty()) {
      if (!current_project_.filepath.empty() &&
          current_project_.format == project::ProjectFormat::kYazeNative &&
          std::filesystem::exists(current_project_.filepath)) {
        auto st = current_project_.UpdateDescriptorKeyOnDisk(
            "graphics_sheets", "source_spec_sha1", adopted_spec_sha1);
        if (st.ok()) {
          current_project_.graphics_sheets.source_spec_sha1 = adopted_spec_sha1;
        }
      } else {
        current_project_.graphics_sheets.source_spec_sha1 = adopted_spec_sha1;
        (void)current_project_.Save();
      }
    }
    if (adopted_rom_sha1.size() == 40 && !current_project_.filepath.empty()) {
      const auto bundle =
          std::filesystem::path(current_project_.filepath).parent_path();
      if (bundle.extension() == ".yazeproj" &&
          std::filesystem::exists(bundle / "manifest.json")) {
        (void)project::UpdateBundleManifestRomChecksum(bundle,
                                                       adopted_rom_sha1);
      }
    }
    if (auto* reloaded_session = session_coordinator_->GetActiveRomSession();
        reloaded_session && reloaded_session->project_context) {
      reloaded_session->project_context->rom_metadata.expected_hash =
          current_project_.rom_metadata.expected_hash;
      reloaded_session->project_context->graphics_sheets.source_spec_sha1 =
          current_project_.graphics_sheets.source_spec_sha1;
      reloaded_session->project_context->RestoreDescriptorBaselineBytes(
          current_project_.loaded_descriptor_bytes());
    }
    CaptureActiveProjectContext();
    RestoreCurrentRomIdentity();
  }

  ResetExternalRomWatch();
  toast_manager_.Show("Reloaded project ROM from disk", ToastType::kSuccess);
  return absl::OkStatus();
}

void EditorManager::ResetExternalRomWatch() {
  if (external_rom_change_noticed_) {
    status_bar_.ClearNotification();
    external_rom_change_noticed_ = false;
    // A staged app update can reclaim the notification on its next poll.
    local_update_ready_ = false;
  }
  watched_rom_path_.clear();
  has_watched_rom_fingerprint_ = false;
}

void EditorManager::PollExternalRomChangeForTest() {
  last_rom_poll_time_ = std::chrono::steady_clock::time_point{};
  PollExternalRomChange();
}

void EditorManager::PollExternalRomChange() {
  if (user_settings_.prefs().test_mode || !session_coordinator_) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_rom_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_rom_poll_time_ < std::chrono::seconds(2)) {
    return;
  }
  last_rom_poll_time_ = now;

  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded() ||
      session->rom.filename().empty()) {
    ResetExternalRomWatch();
    return;
  }

  std::error_code ec;
  const std::filesystem::path rom_path(session->rom.filename());
  if (!std::filesystem::is_regular_file(rom_path, ec) || ec) {
    return;
  }
  const auto mtime = std::filesystem::last_write_time(rom_path, ec);
  if (ec) {
    return;
  }
  const auto size = std::filesystem::file_size(rom_path, ec);
  if (ec) {
    return;
  }
  const bool watching = has_watched_rom_fingerprint_ &&
                        watched_rom_path_ == session->rom.filename();
  if (watching && mtime == watched_rom_mtime_ && size == watched_rom_size_) {
    return;
  }

  // A project can change while another tab is active, even if the publisher
  // preserves its mtime. Compare with the session's loaded bytes on activation.
  bool changed = watching;
  if (session->rom_baseline && !session->rom_baseline->backing_sha256.empty()) {
    auto disk_sha = core::ComputeSourceArtifactFileSha256(rom_path);
    if (!disk_sha.ok()) {
      return;
    }
    changed = *disk_sha != session->rom_baseline->backing_sha256;
  }

  if (!changed && external_rom_change_noticed_) {
    ResetExternalRomWatch();
  }
  watched_rom_path_ = session->rom.filename();
  has_watched_rom_fingerprint_ = true;
  watched_rom_mtime_ = mtime;
  watched_rom_size_ = size;
  if (!changed) {
    return;
  }
  external_rom_change_noticed_ = true;

  const bool dirty = SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
                     session->editors.HasPendingProjectDraftChanges() ||
                     session->project_dirty;
  if (dirty) {
    status_bar_.SetNotification(
        "ROM changed on disk (unsaved edits in Yaze)",
        StatusBarSegmentOptions{.tooltip = "Save or discard your edits before "
                                           "reloading the ROM from disk."});
  } else {
    status_bar_.SetNotification(
        "ROM updated on disk \u2014 Click to Reload",
        StatusBarSegmentOptions{
            .on_click =
                [this, session_id = session->session_id()]() {
                  QueueDeferredAction([this, session_id]() {
                    if (GetCurrentSessionId() != session_id) {
                      return;
                    }
                    auto st = ReloadProjectRom();
                    if (!st.ok()) {
                      toast_manager_.Show(std::string(st.message()),
                                          ToastType::kError);
                    }
                  });
                },
            .tooltip = "Reload the updated ROM from disk into Yaze."});
  }
}

void EditorManager::PollLocalUpdateChannel() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  if (user_settings_.prefs().test_mode) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_update_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_update_poll_time_ < std::chrono::seconds(10)) {
    return;
  }
  last_update_poll_time_ = now;

  auto status_or = core::CheckLocalUpdateChannel();
  if (!status_or.ok()) {
    return;
  }
  cached_local_update_status_ = *status_or;
  if (cached_local_update_status_.update_available && !local_update_ready_) {
    local_update_ready_ = true;
    if (!external_rom_change_noticed_) {
      std::string tooltip =
          "Install the latest staged Yaze build and reopen your project.";
      if (!cached_local_update_status_.staged_label.empty()) {
        tooltip = absl::StrFormat(
            "Install the latest staged Yaze build (%s) and reopen your "
            "project.",
            cached_local_update_status_.staged_label);
      }
      status_bar_.SetNotification(
          "Yaze update ready \u2014 Click to Update & Relaunch",
          StatusBarSegmentOptions{.on_click =
                                      [this]() {
                                        QueueDeferredAction([this]() {
                                          auto st = TriggerUpdateAndRelaunch();
                                          if (!st.ok()) {
                                            toast_manager_.Show(
                                                std::string(st.message()),
                                                ToastType::kWarning);
                                          }
                                        });
                                      },
                                  .tooltip = tooltip});
    }
  }
#endif
}

bool EditorManager::CanTriggerUpdateAndRelaunch() const {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  if (user_settings_.prefs().test_mode) {
    return false;
  }
  return !cached_local_update_status_.updater_script_path.empty() ||
         !core::DefaultLocalUpdaterScriptPath().empty();
#else
  return false;
#endif
}

absl::Status EditorManager::TriggerUpdateAndRelaunch() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  if (HasAnySessionPendingUnsavedWork() || HasPendingRomSaveConfirmation()) {
    return absl::FailedPreconditionError(
        "Save or discard unsaved changes before updating Yaze");
  }
  ASSIGN_OR_RETURN(const auto status, core::CheckLocalUpdateChannel());
  cached_local_update_status_ = status;
  std::error_code ec;
  if (status.updater_script_path.empty() ||
      !std::filesystem::is_regular_file(status.updater_script_path, ec) || ec) {
    return absl::NotFoundError(
        "yaze-update helper is not installed (~/.yaze/bin/yaze-update)");
  }
  if (!status.update_available) {
    toast_manager_.Show("Yaze is already on the latest staged build",
                        ToastType::kInfo);
    return absl::OkStatus();
  }

  std::filesystem::path log_dir;
  if (const char* home = std::getenv("HOME");
      home != nullptr && *home != '\0') {
    log_dir = std::filesystem::path(home) / ".yaze" / "logs";
    std::filesystem::create_directories(log_dir, ec);
  }
  const std::string script_str = status.updater_script_path.string();
  const std::string pid_str = std::to_string(static_cast<long>(getpid()));
  const std::string log_str =
      log_dir.empty() ? "/dev/null" : (log_dir / "yaze-update.log").string();

  std::string resume_project;
  std::string resume_room;
  if (current_project_.project_opened() &&
      IsCurrentProjectContextOwnedBySession(GetCurrentSessionId())) {
    const auto target =
        project::CanonicalProjectOpenTarget(current_project_.filepath);
    resume_project = std::filesystem::absolute(target, ec).string();
    if (ec) {
      return absl::FailedPreconditionError(absl::StrCat(
          "Cannot resolve the project path for relaunch: ", ec.message()));
    }
    if (const auto* editor = GetCurrentEditor();
        editor && editor->type() == EditorType::kDungeon) {
      const auto* dungeon = static_cast<const DungeonEditorV2*>(editor);
      resume_room = std::to_string(dungeon->current_room_id());
    }
  }

  const pid_t child = fork();
  if (child < 0) {
    return absl::InternalError("Failed to spawn yaze-update helper process");
  }
  if (child == 0) {
    setsid();
    const int dev_null = open("/dev/null", O_RDONLY);
    if (dev_null >= 0) {
      dup2(dev_null, STDIN_FILENO);
      if (dev_null > STDERR_FILENO) {
        close(dev_null);
      }
    }
    const int log_fd =
        open(log_str.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (log_fd >= 0) {
      dup2(log_fd, STDOUT_FILENO);
      dup2(log_fd, STDERR_FILENO);
      if (log_fd > STDERR_FILENO) {
        close(log_fd);
      }
    }
    // execl stops at the first null flag, including the project-only path.
    execl(script_str.c_str(), script_str.c_str(), "--wait-pid", pid_str.c_str(),
          "--relaunch", resume_project.empty() ? nullptr : "--project",
          resume_project.c_str(), resume_room.empty() ? nullptr : "--room",
          resume_room.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }

  Quit();
  return absl::OkStatus();
#else
  return absl::UnimplementedError(
      "Self-update & relaunch is only supported on macOS");
#endif
}

void EditorManager::AdmitProjectSessionPageTile16(const RomSession& session,
                                                  Rom* rom) const {
  if (active_project_context_session_id_ == session.session_id() &&
      session.project_context.has_value()) {
    RomLifecycleManager::AdmitProjectPageTile16(current_project_, rom);
  }
}

absl::Status EditorManager::ValidateLyraTerrainProjectContext() const {
  if (!current_project_.project_opened() || current_project_.filepath.empty()) {
    return absl::FailedPreconditionError(
        "Save a Yaze project before creating or opening Lyra terrain");
  }
  if (!IsCurrentProjectContextOwnedBySession(GetCurrentSessionId())) {
    return absl::FailedPreconditionError(
        "Lyra terrain requires its project session to be active");
  }
  auto* rom = GetCurrentRom();
  if (!rom || !rom->is_loaded() || !GetCurrentEditorSet()) {
    return absl::FailedPreconditionError(
        "Load the project's ROM before creating or opening Lyra terrain");
  }
  return absl::OkStatus();
}

absl::Status EditorManager::CreateLyraTerrain() {
  RETURN_IF_ERROR(ValidateLyraTerrainProjectContext());
  RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld = GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  if (!overworld) {
    return absl::NotFoundError("Overworld editor is unavailable");
  }
  const auto previous_source = current_project_.lyra_terrain_file;
  RETURN_IF_ERROR(overworld->CreateLyraTerrain());
  if (previous_source != current_project_.lyra_terrain_file ||
      overworld->HasPendingProjectDraftChanges()) {
    MarkCurrentProjectDirty();
  }
  CaptureActiveProjectContext();
  SwitchToEditor(EditorType::kOverworld, true);
  return absl::OkStatus();
}

absl::Status EditorManager::OpenLyraTerrain() {
  RETURN_IF_ERROR(ValidateLyraTerrainProjectContext());
  util::FileDialogOptions options;
  options.filters.push_back({"Lyra terrain source", "json"});
  return OpenLyraTerrainFromPath(
      util::FileDialogWrapper::ShowOpenFileDialog(options));
}

absl::Status EditorManager::OpenLyraTerrainFromPath(const std::string& path) {
  if (path.empty()) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(ValidateLyraTerrainProjectContext());
  RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld = GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  if (!overworld) {
    return absl::NotFoundError("Overworld editor is unavailable");
  }
  const auto previous_source = current_project_.lyra_terrain_file;
  RETURN_IF_ERROR(overworld->OpenLyraTerrain(path));
  if (previous_source != current_project_.lyra_terrain_file) {
    MarkCurrentProjectDirty();
  }
  CaptureActiveProjectContext();
  SwitchToEditor(EditorType::kOverworld, true);
  return absl::OkStatus();
}

absl::Status EditorManager::AdoptCurrentRomHashForProject() {
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError("No project is open");
  }
  const std::string adopted = rom_lifecycle_.AdoptableRomHash();
  if (adopted.empty()) {
    return absl::FailedPreconditionError("No loaded ROM identity to adopt");
  }
  return RecordProjectRomHash(adopted);
}

void EditorManager::StageDescriptorSaveConflict(
    std::optional<std::string> pending_rom_hash_adoption) {
  CaptureActiveProjectEditingState();
  auto* save_session = session_coordinator_
                           ? session_coordinator_->GetActiveRomSession()
                           : nullptr;
  const auto mismatch = project::InspectRomIdentityMismatch(
      nullptr, 0, current_project_.filepath, current_project_);
  DescriptorSaveConflict conflict;
  conflict.project_filepath = current_project_.filepath;
  conflict.disk_mtime = mismatch.rom_mtime;
  conflict.pending_rom_hash_adoption = std::move(pending_rom_hash_adoption);
  const size_t active_idx = GetCurrentSessionIndex();
  const bool has_rom_work = SessionHasPendingRomWork(active_idx);
  const bool has_project_settings_edits =
      (save_session != nullptr && save_session->project_dirty) ||
      (project_management_panel_ != nullptr &&
       project_management_panel_->IsProjectDirty());
  const bool has_editor_drafts =
      save_session != nullptr &&
      (save_session->editors.HasPendingProjectDraftChanges() ||
       (save_session->project_file_editor_state.initialized &&
        save_session->project_file_editor_state.modified));
  if (has_rom_work || has_editor_drafts || has_project_settings_edits) {
    conflict.can_reload = false;
    conflict.reload_disabled_reason =
        "Save As or discard unsaved ROM, project-setting, or editor edits "
        "before reloading project.yaze from disk";
  }
  pending_descriptor_save_conflict_ = std::move(conflict);
  if (popup_manager_) {
    popup_manager_->Show(PopupID::kProjectDescriptorChanged);
  }
}

absl::Status EditorManager::RecordProjectRomHash(const std::string& adopted) {
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError("No project is open");
  }
  // Write only expected_hash in the project descriptor (and manifest romChecksum
  // on .yazeproj bundles), preserving comments and external formatting.
  const std::string previous = current_project_.rom_metadata.expected_hash;
  absl::Status status;
  if (!current_project_.filepath.empty() &&
      current_project_.format == project::ProjectFormat::kYazeNative &&
      std::filesystem::exists(current_project_.filepath)) {
    status = current_project_.UpdateDescriptorKeyOnDisk("rom", "expected_hash",
                                                        adopted);
    if (!status.ok() &&
        absl::StrContains(status.message(), "not an INI project file")) {
      current_project_.rom_metadata.expected_hash = adopted;
      status = current_project_.Save();
    }
  } else {
    current_project_.rom_metadata.expected_hash = adopted;
    status = current_project_.Save();
  }
  if (!status.ok()) {
    current_project_.rom_metadata.expected_hash = previous;
    if (!pending_project_open_transition_ &&
        absl::IsFailedPrecondition(status) &&
        absl::StrContains(status.message(),
                          "Project descriptor changed on disk")) {
      StageDescriptorSaveConflict(adopted);
    }
    return status;
  }
  const std::string sha1 = rom_lifecycle_.current_rom_sha1();
  const std::filesystem::path bundle =
      std::filesystem::path(current_project_.filepath).parent_path();
  if (sha1.size() == 40 && bundle.extension() == ".yazeproj" &&
      std::filesystem::exists(bundle / "manifest.json")) {
    if (auto manifest_status =
            project::UpdateBundleManifestRomChecksum(bundle, sha1);
        !manifest_status.ok()) {
      LOG_WARN("EditorManager", "manifest romChecksum not updated: %s",
               std::string(manifest_status.message()).c_str());
    }
  }
  // Graphics layout resolution reads the session's copy of the project.
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession();
        session && session->project_context) {
      session->project_context->rom_metadata.expected_hash = adopted;
    }
  }
  return absl::OkStatus();
}

absl::Status EditorManager::CheckProjectSaveLeaseAllowed() const {
  if (!current_project_.project_opened()) {
    return absl::OkStatus();
  }
  const std::string lock_path = ResolveProjectEditorLockPath(current_project_);
  if (lock_path.empty()) {
    return absl::OkStatus();
  }
  auto it = project_editor_locks_.find(lock_path);
  if (it != project_editor_locks_.end() && it->second) {
    return it->second->CheckSaveAllowed();
  }
  return absl::OkStatus();
}

void EditorManager::PollProjectAssets() {
  if (user_settings_.prefs().test_mode || !current_project_.project_opened()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_asset_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_asset_poll_time_ < std::chrono::milliseconds(250)) {
    return;
  }
  last_asset_poll_time_ = now;
  const auto changes = project_asset_watcher_.Poll(now);
  if (!changes.any()) {
    return;
  }
  if (changes.rom_dirty) {
    last_rom_poll_time_ = std::chrono::steady_clock::time_point{};
    PollExternalRomChange();
  }
  if (changes.proposals_changed) {
    if (proposal_inbox_) {
      proposal_inbox_->Poll(&current_project_, /*force=*/true);
    }
    if (agent_ui_) {
      agent_ui_->RefreshInbox();
    }
  }
  if (changes.review_boards_changed && window_manager_.GetActiveSessionId()) {
    if (auto* view =
            dynamic_cast<ReviewBoardsView*>(window_manager_.GetWindowContent(
                window_manager_.GetActiveSessionId(), "agent.review_boards"))) {
      view->SetProjectContext(&current_project_);
      view->ForceRefresh();
    }
  }
  if (changes.wall_kits_changed || changes.custom_objects_changed ||
      changes.descriptor_changed) {
    RefreshHackWorkflowBackend();
  }
}

absl::Status EditorManager::SaveProject() {
  RETURN_IF_ERROR(CheckProjectSaveLeaseAllowed());
  CaptureActiveProjectEditingState();
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession();
        session && session->project_file_editor_state.initialized &&
        session->project_file_editor_state.modified &&
        ProjectFileDraftTargetsCurrentProject()) {
      return absl::FailedPreconditionError(
          "Raw project file also has unsaved changes; use raw Save As to "
          "preserve that draft before saving project settings");
    }
  }
  auto* save_session = session_coordinator_
                           ? session_coordinator_->GetActiveRomSession()
                           : nullptr;
  const bool source_selected = core::GfxSheetSource::Selected(current_project_);
  if (save_session != nullptr && IsPlanningOnlyProjectSave(*save_session) &&
      (!source_selected ||
       !SessionHasPendingRomWork(GetCurrentSessionIndex()))) {
    // The plan is a live reference outside the build: its own CAS save is the
    // whole Save, leaving the descriptor and native receipt untouched.
    return save_session->editors.SavePlanningProjectDraft();
  }
  auto* existing_gfx =
      save_session
          ? static_cast<GraphicsEditor*>(
                save_session->editors.GetExistingEditor(EditorType::kGraphics))
          : nullptr;
  const bool has_pending_source_draft =
      source_selected && existing_gfx != nullptr &&
      (existing_gfx->HasPendingSourceChanges() ||
       existing_gfx->HasPendingRomGraphicsChanges());
  if (current_project_.project_opened() && !has_pending_source_draft &&
      !allow_external_descriptor_overwrite_once_) {
    auto desc_status = current_project_.CheckDescriptorUnchangedOnDisk();
    if (!desc_status.ok()) {
      StageDescriptorSaveConflict();
      return desc_status;
    }
  }
  if (source_selected && !rom_lifecycle_.HasPendingRomSave()) {
    if (save_session && save_session->native_save_completion_pending &&
        !SessionHasPendingUnsavedWork(GetCurrentSessionIndex()))
      return CompletePendingProjectNativeSave();
    return SaveRom();
  }
  std::optional<core::GfxSheetSource> source_without_editor;
  core::GfxSheetSource* graphics_source = nullptr;
  GraphicsEditor* source_editor = nullptr;
  std::optional<core::GfxSheetSource::Plan> source_plan;
  std::unique_ptr<PreparedRomSave> prepared_rom;
  if (source_selected) {
    if (!save_session)
      return absl::FailedPreconditionError(
          "Source save needs its owning session");
    auto& editors = save_session->editors;
    const auto* dungeon = static_cast<DungeonEditorV2*>(
        editors.GetExistingEditor(EditorType::kDungeon));
    const auto* overworld = static_cast<OverworldEditor*>(
        editors.GetExistingEditor(EditorType::kOverworld));
    const auto* message = static_cast<MessageEditor*>(
        editors.GetExistingEditor(EditorType::kMessage));
    source_editor = static_cast<GraphicsEditor*>(
        editors.GetExistingEditor(EditorType::kGraphics));
    // These producers still publish independently. Refuse their pending work
    // before retirement, backup, or any artifact publication.
    if (editors.HasPendingSpriteChanges() ||
        editors.HasPendingPlanningProjectDraftChanges() ||
        (save_session->project_file_editor_state.initialized &&
         save_session->project_file_editor_state.modified) ||
        (dungeon && dungeon->HasPendingProjectDraftChanges()) ||
        (overworld && overworld->HasPendingProjectDraftChanges()) ||
        (source_editor &&
         source_editor->HasIndependentPendingScratchChanges()) ||
        (message && message->HasUnpublishedMessageSourceChanges()))
      return absl::FailedPreconditionError(
          "Coordinated Save cannot publish pending scratch, sprite, planning, "
          "raw project, or independent project-source drafts; nothing "
          "published and all edits retained");
    RETURN_IF_ERROR(PrepareActiveProjectContextForSave().status());
    project::YazeProject layout_project = current_project_;
    if (save_session->rom.dirty() && save_session->rom_baseline &&
        !layout_project.rom_metadata.expected_hash.empty() &&
        save_session->rom_baseline->hashes.Match(
            layout_project.rom_metadata.expected_hash) !=
            util::RomHashMatch::kMismatch) {
      // Pending in-session ROM edits (e.g. resealed tail-map graphics) change
      // save_session->rom's live hash before PrepareRomSave runs; verify
      // expected_hash against the loaded/committed session baseline while
      // still validating the live ROM's graphics layout and role.
      layout_project.rom_metadata.expected_hash.clear();
    }
    RETURN_IF_ERROR(
        core::ResolveGfxSheetLayout(save_session->rom, layout_project)
            .status());
    if (save_session->game_data.gfx_sheet_source) {
      graphics_source = &*save_session->game_data.gfx_sheet_source;
    } else {
      ASSIGN_OR_RETURN(source_without_editor,
                       core::GfxSheetSource::Load(current_project_));
      if (!allow_external_descriptor_overwrite_once_ &&
          current_project_.loaded_descriptor_bytes().has_value()) {
        source_without_editor->RebaseDescriptorBaseline(
            *current_project_.loaded_descriptor_bytes());
      }
      graphics_source = &*source_without_editor;
    }
    if (source_editor && save_session->game_data.gfx_sheet_source) {
      ASSIGN_OR_RETURN(source_plan, source_editor->PrepareSourceProjectSave());
    } else {
      ASSIGN_OR_RETURN(source_plan,
                       graphics_source->Prepare(current_project_, {}));
    }
    if (SessionHasPendingRomWork(GetCurrentSessionIndex())) {
      ASSIGN_OR_RETURN(
          prepared_rom,
          PrepareRomSave(std::nullopt, RomGraphicsSaveMode::kSourceArtifacts));
    }
  }
  // Every other project Save commits build-owned work: the descriptor and
  // any terrain/sprite/dungeon drafts. Retire the prior native commit before
  // any of those bytes change.
  const bool build_owned =
      current_project_.project_opened() && save_session != nullptr;
  if (build_owned)
    RETURN_IF_ERROR(
        core::CheckNativeSaveReceiptOwner(current_project_.filepath));
  if (!source_selected) {
    if (build_owned)
      RETURN_IF_ERROR(RetireNativeSaveTransfer("rebound"));
    RETURN_IF_ERROR(PrepareActiveProjectEditorDraftsForSave());
  }
  CaptureActiveProjectContext();
  if (!current_project_.project_opened()) {
    return CreateNewProject();
  }

  absl::Status status;
  std::vector<std::string> save_warnings;
  if (source_plan) {
    auto candidate = current_project_;
    ApplyProjectSaveSettings(&candidate, /*include_recent_files=*/true);
    candidate.graphics_sheets.source_spec_sha1 = source_plan->sha1;
    auto updates = source_plan->updates;
    const auto read_input =
        [](const std::filesystem::path& path) -> absl::StatusOr<std::string> {
      std::error_code error;
      if (!std::filesystem::is_regular_file(path, error) || error ||
          std::filesystem::file_size(path, error) > 64 * 1024 * 1024 || error)
        return absl::FailedPreconditionError(
            "Coordinated Save input is not a bounded regular file");
      std::ifstream input(path, std::ios::binary);
      if (!input)
        return absl::FailedPreconditionError(
            "Coordinated Save input is unreadable");
      std::string bytes{std::istreambuf_iterator<char>(input), {}};
      if (input.bad())
        return absl::DataLossError("Coordinated Save input read failed");
      return bytes;
    };
    const auto rom_path = candidate.GetAbsolutePath(candidate.rom_filename);
    std::error_code identity_error;
    if (!std::filesystem::equivalent(rom_path, save_session->rom.filename(),
                                     identity_error) ||
        identity_error)
      return absl::FailedPreconditionError(
          "Coordinated Save ROM no longer belongs to this project session");
    ASSIGN_OR_RETURN(auto disk_rom, read_input(rom_path));
    if (!save_session->rom_baseline ||
        core::ComputeSourceArtifactSha256(disk_rom) !=
            save_session->rom_baseline->backing_sha256)
      return absl::FailedPreconditionError(
          "ROM backing file differs from the loaded source project; draft "
          "retained");
    if (prepared_rom) {
      std::optional<std::string> disk_collision;
      if (!prepared_rom->collision_source.empty()) {
        std::error_code error;
        const bool exists =
            std::filesystem::exists(prepared_rom->collision_source, error);
        if (error)
          return absl::FailedPreconditionError(
              "Cannot inspect collision source before coordinated Save");
        if (exists) {
          ASSIGN_OR_RETURN(disk_collision,
                           read_input(prepared_rom->collision_source));
        }
      }
      ASSIGN_OR_RETURN(auto artifacts,
                       RomFileManager::PrepareSaveArtifacts(
                           prepared_rom->rom, rom_path, disk_rom,
                           prepared_rom->collision_source, disk_collision));
      // Match Open's adoption policy so it leaves the Save receipt valid.
      const auto& identity = artifacts.rom_identity;
      candidate.rom_metadata.expected_hash =
          candidate.rom_metadata.adopt_hash_on_open && !identity.sha1.empty()
              ? identity.sha1
              : identity.crc32;
      for (auto& update : artifacts.updates)
        updates.push_back(std::move(update));
      save_warnings = std::move(artifacts.warnings);
    } else {
      updates.push_back({rom_path, disk_rom, disk_rom});
    }
    if (!candidate.hack_manifest_file.empty()) {
      const auto manifest =
          candidate.GetAbsolutePath(candidate.hack_manifest_file);
      ASSIGN_OR_RETURN(auto bytes, read_input(manifest));
      updates.push_back({manifest, bytes, bytes});
    }
    std::vector<std::filesystem::path> targets{candidate.filepath};
    for (const auto& update : updates)
      targets.push_back(update.target);
    RETURN_IF_ERROR(core::ValidateSourceArtifactPublicationTargets(targets));
    if (prepared_rom)
      RETURN_IF_ERROR(rom_file_manager_.CreateSaveBackup(prepared_rom->rom));
    RETURN_IF_ERROR(RetireNativeSaveTransfer("rebound"));
    std::string saved_descriptor;
    auto save_project = [&]() -> absl::Status {
      ASSIGN_OR_RETURN(
          saved_descriptor,
          candidate.SaveWithSourceArtifacts(
              std::move(updates),
              [&]() { return core::GfxSheetSource::Load(candidate).status(); },
              source_plan->descriptor));
      return absl::OkStatus();
    };
    // The converter and project publisher both acquire the publication lock.
    // Finish each converter before opening the project transaction. If it
    // fails, the character save restores the source pages for a retry.
    status = (source_editor && source_editor->HasPendingScratchChanges())
                 ? source_editor->SaveScratchAssets(save_project)
                 : save_project();
    if (status.ok()) {
      if (prepared_rom) {
        prepared_rom->rom->set_dirty(false);
        prepared_rom->Commit();
        CaptureCurrentRomIdentity(/*preserve_editing_source=*/true);
        save_session->backup_restore_pending = false;
        rom_lifecycle_.CancelRomWriteConfirm();
      }
      current_project_ = std::move(candidate);
      if (source_editor && save_session->game_data.gfx_sheet_source)
        source_editor->ProjectSourceSaveCommitted(std::move(*source_plan),
                                                  std::move(saved_descriptor));
      else
        graphics_source->Commit(std::move(*source_plan),
                                std::move(saved_descriptor));
    }
  } else {
    ApplyProjectSaveSettings(&current_project_, /*include_recent_files=*/true);
    status = allow_external_descriptor_overwrite_once_
                 ? current_project_.SaveAllowingExternalDescriptorOverwrite()
                 : current_project_.Save();
  }
  if (status.ok()) {
    if (auto* editors = GetCurrentEditorSet())
      editors->ProjectSaveCommitted();
    if (project_management_panel_) {
      project_management_panel_->SetProjectDirty(false);
    }
    if (session_coordinator_) {
      if (auto* session = session_coordinator_->GetActiveRomSession()) {
        session->project_dirty = false;
      }
    }
    RebaseCleanProjectFileDraft(current_project_.filepath);
    for (const auto& warning : save_warnings)
      toast_manager_.Show(warning, ToastType::kWarning, 10.0f);
  }
  CaptureActiveProjectContext();
  if (status.ok()) {
    project_asset_watcher_.RefreshBaseline();
  }
  if (!status.ok() || !build_owned) {
    return status;
  }
  save_session->native_save_completion_pending = true;
  if (source_selected) {
    save_session->native_save_completion_save_as = false;
    return RecordCompletedNativeSave(current_project_,
                                     save_session->rom.filename(), false,
                                     /*rom_written=*/prepared_rom != nullptr);
  }
  if (rom_lifecycle_.ShouldDeferProjectNativeCompletion()) {
    return absl::OkStatus();
  }
  return CompletePendingProjectNativeSave();
}

void EditorManager::ApplyProjectSaveSettings(project::YazeProject* project,
                                             bool include_recent_files) {
  if (!GetCurrentRom() || !GetCurrentEditorSet()) {
    return;
  }
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      project->feature_flags = session->feature_flags;
    }
  }
  project->workspace_settings.font_global_scale =
      user_settings_.prefs().font_global_scale;
  project->workspace_settings.autosave_enabled =
      user_settings_.prefs().autosave_enabled;
  project->workspace_settings.autosave_interval_secs =
      user_settings_.prefs().autosave_interval;
  project->workspace_settings.backup_on_save =
      user_settings_.prefs().backup_before_save;
  if (!include_recent_files) {
    return;
  }
  auto& manager = project::RecentFilesManager::GetInstance();
  project->workspace_settings.recent_files.clear();
  for (const auto& file : manager.GetRecentFiles()) {
    project->workspace_settings.recent_files.push_back(file);
  }
}

// True when a project Save would write the descriptor bytes already on disk,
// apart from its timestamp and the recent-files list, which are not build
// inputs.
bool EditorManager::ProjectDescriptorMatchesDisk() {
  if (current_project_.filepath.empty() ||
      current_project_.music_persistence.storage_key.empty()) {
    return false;
  }
  CaptureActiveProjectContext();
  project::YazeProject candidate = current_project_;
  ApplyProjectSaveSettings(&candidate, /*include_recent_files=*/false);
  candidate.NormalizePathsToAbsolute();
  const auto serialized = candidate.SerializeToString();
  std::ifstream input(current_project_.filepath, std::ios::binary);
  if (!serialized.ok() || !input.is_open()) {
    return false;
  }
  const std::string on_disk((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
  return !input.bad() && on_disk == *serialized;
}

bool EditorManager::IsPlanningOnlyProjectSave(const RomSession& session) {
  return current_project_.project_opened() && !session.project_dirty &&
         !session.native_save_completion_pending &&
         !(session.project_file_editor_state.initialized &&
           session.project_file_editor_state.modified) &&
         !session.editors.HasPendingBuildProjectDraftChanges() &&
         session.editors.HasPendingPlanningProjectDraftChanges() &&
         ProjectDescriptorMatchesDisk();
}

void EditorManager::MarkCurrentProjectDirty() {
  if (project_management_panel_) {
    project_management_panel_->SetProjectDirty(true);
  }
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      session->project_dirty = true;
    }
  }
}

bool EditorManager::IsCurrentProjectDirty() const {
  if (!session_coordinator_) {
    return project_management_panel_ &&
           project_management_panel_->IsProjectDirty();
  }
  const auto* session = session_coordinator_->GetActiveRomSession();
  return session != nullptr &&
         (session->project_dirty ||
          session->editors.HasPendingProjectDraftChanges());
}

RomLifecycleManager::ActiveProjectEditingSaveCallbacks
EditorManager::MakeActiveProjectEditingSaveCallbacks() {
  return RomLifecycleManager::ActiveProjectEditingSaveCallbacks{
      .capture_editing_state =
          [this](
              const RomLifecycleManager::ProjectEditingSaveBinding& binding) {
            RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
                binding, current_project_));
            CaptureActiveProjectEditingState();
            return rom_lifecycle_.ValidateLiveProjectIdentity(binding,
                                                              current_project_);
          },
      .save_project_descriptor =
          [this](
              const RomLifecycleManager::ProjectEditingSaveBinding& binding) {
            RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
                binding, current_project_));
            const auto status = SaveProject();
            RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
                binding, current_project_));
            return status;
          },
      .save_raw_project_file =
          [this](const RomLifecycleManager::ProjectEditingSaveBinding& binding)
          -> absl::Status {
        RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
            binding, current_project_));
        if (project_file_editor_.filepath().empty()) {
          return absl::FailedPreconditionError(
              "Project file draft has no destination; use Save As first");
        }
        RETURN_IF_ERROR(project_file_editor_.SaveFile());
        RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
            binding, current_project_));
        auto* session = session_coordinator_->GetActiveRomSession();
        session->project_file_editor_state =
            project_file_editor_.CaptureState();
        RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
            binding, current_project_));
        return absl::OkStatus();
      },
      .raw_draft_targets_current_project =
          [this](const RomLifecycleManager::ProjectEditingSaveBinding& binding)
          -> absl::StatusOr<bool> {
        RETURN_IF_ERROR(rom_lifecycle_.ValidateLiveProjectIdentity(
            binding, current_project_));
        return ProjectFileDraftTargetsCurrentProject();
      },
  };
}

absl::Status EditorManager::SaveActiveProjectEditingWork(bool allow_dialogs) {
  if (core::GfxSheetSource::Selected(current_project_))
    return SaveCurrentSession(allow_dialogs);
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  const size_t session_id = GetCurrentSessionId();
  const size_t session_index = GetCurrentSessionIndex();
  CaptureActiveProjectContext();
  ASSIGN_OR_RETURN(const auto binding,
                   rom_lifecycle_.CaptureProjectEditingSaveBinding(
                       session_id, SessionHasPendingRomWork(session_index),
                       current_project_));
  return rom_lifecycle_.SaveActiveProjectEditingWork(
      binding, allow_dialogs, MakeActiveProjectEditingSaveCallbacks());
}

absl::Status EditorManager::AutosaveActiveSession() {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  if (core::GfxSheetSource::Selected(current_project_)) {
    if (auto* session = session_coordinator_->GetActiveRomSession();
        session && session->backup_restore_pending)
      return absl::CancelledError(
          "Staged backup restore requires an explicit Save ROM");
    return SaveCurrentSession(/*allow_dialogs=*/false);
  }
  const size_t session_index = GetCurrentSessionIndex();
  const size_t session_id = GetCurrentSessionId();
  CaptureActiveProjectContext();
  ASSIGN_OR_RETURN(const auto binding,
                   rom_lifecycle_.CaptureProjectEditingSaveBinding(
                       session_id, SessionHasPendingRomWork(session_index),
                       current_project_));
  RETURN_IF_ERROR(rom_lifecycle_.SaveProjectWorkBeforeRomSave(
      binding, /*allow_dialogs=*/false,
      MakeActiveProjectEditingSaveCallbacks()));
  if (GetCurrentSessionId() != session_id) {
    return absl::FailedPreconditionError(
        "The active session changed while saving project work");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (session != nullptr && session->backup_restore_pending) {
    return absl::CancelledError(
        "Staged backup restore requires an explicit Save ROM");
  }
  if (SessionHasPendingRomWork(session_index)) {
    RETURN_IF_ERROR(SaveRom());
  } else {
    RETURN_IF_ERROR(CompletePendingProjectNativeSave());
  }
  if (SessionHasPendingUnsavedWork(session_index)) {
    return absl::FailedPreconditionError(
        "Autosave left unsaved project or ROM work");
  }
  return absl::OkStatus();
}

void EditorManager::ResolvePotItemSaveConfirmation(
    PotItemSaveDecision decision) {
  // Map EditorManager enum to RomLifecycleManager enum
  auto lifecycle_decision =
      static_cast<RomLifecycleManager::PotItemSaveDecision>(
          static_cast<int>(decision));
  rom_lifecycle_.ResolvePotItemSaveConfirmation(lifecycle_decision);

  if (decision == PotItemSaveDecision::kCancel) {
    CancelPendingRomSave();
    toast_manager_.Show("Save cancelled", ToastType::kInfo);
    return;
  }

  auto status = ResumePendingRomSave();
  if (!absl::IsCancelled(status) && !status.ok()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to save ROM: %s", status.message()),
        ToastType::kError);
  }
}

absl::Status EditorManager::SaveProjectAs() {
  // Get current project name for default filename
  std::string default_name = current_project_.project_opened()
                                 ? current_project_.GetDisplayName()
                                 : "untitled_project";

  auto file_path =
      util::FileDialogWrapper::ShowSaveFileDialog(default_name, "yaze");
  if (file_path.empty()) {
    return absl::OkStatus();
  }

  return SaveProjectAs(file_path);
}

absl::Status EditorManager::SaveProjectAs(const std::string& filepath) {
  if (filepath.empty()) {
    return absl::InvalidArgumentError("Project file path cannot be empty");
  }
  CaptureActiveProjectEditingState();
  std::string file_path = filepath;

  // Ensure a project extension.
  if (!(absl::EndsWith(file_path, ".yaze") ||
        absl::EndsWith(file_path, ".yazeproj"))) {
    file_path += ".yaze";
  }
  if (SessionCoordinator::PathsReferToSameBackingFile(current_project_.filepath,
                                                      file_path)) {
    return SaveProject();
  }
  if (core::GfxSheetSource::Selected(current_project_))
    return absl::FailedPreconditionError(
        "Graphics source Save As requires an independent source owner; save "
        "this project normally");
  if (auto* editors = GetCurrentEditorSet();
      editors && editors->HasPendingPlanningProjectDraftChanges()) {
    return absl::FailedPreconditionError(
        "Save or discard plan edits before saving the project to another file");
  }

  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession();
        session && session->project_file_editor_state.initialized &&
        session->project_file_editor_state.modified &&
        SessionCoordinator::PathsReferToSameBackingFile(
            session->project_file_editor_state.filepath, file_path)) {
      return absl::FailedPreconditionError(
          "Raw project draft targets the selected file; preserve it with "
          "raw Save As before overwriting that destination");
    }
  }

  OverworldEditor* lyra_editor = nullptr;
  const auto* active_rom = GetCurrentRom();
  const bool native_terrain =
      active_rom &&
      rom::IsNativeSpecialOverworldLayout(active_rom->InspectLyraLayout());
  if (!current_project_.lyra_terrain_file.empty() ||
      (current_project_.IsOracleCompatible() && !native_terrain)) {
    RETURN_IF_ERROR(ValidateLyraTerrainProjectContext());
    RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kOverworld));
    lyra_editor = GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
        EditorType::kOverworld);
    if (!lyra_editor || !lyra_editor->lyra_canvas_.loaded()) {
      return lyra_editor && !lyra_editor->lyra_canvas_status_.ok()
                 ? lyra_editor->lyra_canvas_status_
                 : absl::FailedPreconditionError(
                       "Project Lyra terrain is unavailable");
    }
  }
  // Dungeon property drafts still join the saved descriptor. Lyra publishes
  // directly into its new owner instead of flushing into the original source.
  // Refuse the rebind before writing either owner if the previous native
  // transfer cannot be durably retired. A failed Save As leaves it retired.
  RETURN_IF_ERROR(RetireNativeSaveTransfer("rebound"));
  RETURN_IF_ERROR(PrepareActiveProjectEditorDraftsForSave(
      /*publish_lyra=*/lyra_editor == nullptr));
  CaptureActiveProjectContext();

  std::string old_filepath = current_project_.filepath;
  absl::Status save_status;
  if (lyra_editor) {
    save_status =
        lyra_editor->SaveProjectTerrainAs(&current_project_, file_path);
  } else {
    current_project_.filepath = file_path;
    save_status = current_project_.Save();
  }
  if (save_status.ok()) {
    if (auto* editors = GetCurrentEditorSet())
      editors->ProjectSaveCommitted();
    if (project_management_panel_) {
      project_management_panel_->SetProjectDirty(false);
    }
    if (session_coordinator_) {
      if (auto* session = session_coordinator_->GetActiveRomSession()) {
        session->project_dirty = false;
      }
    }
    SyncLayoutScopeFromCurrentProject();
    RebaseCleanProjectFileDraft(file_path);
    CaptureActiveProjectContext();

    // Add to recent files
    auto& manager = project::RecentFilesManager::GetInstance();
    manager.AddFile(file_path);
    manager.Save();

    const auto catalog_path = core::PaletteCatalog::ResolvePathForProject(
        file_path, current_project_.palette_catalog_file);
    if (!current_project_.palette_catalog_file.empty() &&
        absl::IsInvalidArgument(catalog_path.status())) {
      toast_manager_.Show(
          absl::StrFormat(
              "Project saved as: %s. Its palette catalog cannot load from this "
              "folder. Copy the catalog into the new project folder, then "
              "update palette_catalog_file in Edit Project File.",
              file_path),
          editor::ToastType::kWarning, 10.0f);
    } else {
      toast_manager_.Show(absl::StrFormat("Project saved as: %s", file_path),
                          editor::ToastType::kSuccess);
    }
  } else {
    // Restore old filepath on failure
    current_project_.filepath = old_filepath;
    toast_manager_.Show(
        absl::StrFormat("Failed to save project: %s", save_status.message()),
        editor::ToastType::kError);
  }

  CaptureActiveProjectContext();

  if (!save_status.ok()) {
    return save_status;
  }
  const auto retirement = RetireNativeSaveTransfer("rebound");
  if (!retirement.ok()) {
    return absl::FailedPreconditionError(
        "Project saved as, but its retired native-save context could not be "
        "updated: " +
        std::string(retirement.message()));
  }
  // The new owner's receipt is part of Save As; a failed completion stays
  // pending so a Save without new edits retries it.
  if (auto* session = session_coordinator_
                          ? session_coordinator_->GetActiveRomSession()
                          : nullptr) {
    session->native_save_completion_pending = true;
    session->native_save_completion_save_as = true;
  }
  return CompletePendingProjectNativeSave();
}

absl::Status EditorManager::ValidateProjectBuildEditorReadiness() const {
  const_cast<EditorManager*>(this)->CaptureActiveProjectEditingState();
  if (auto* editors = GetCurrentEditorSet()) {
    RETURN_IF_ERROR(editors->ValidateBuildRunEditorReadiness());
  }
  const size_t session_index = GetCurrentSessionIndex();
  if (SessionHasPendingUnsavedWork(session_index)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Save project and ROM changes before building: %s",
                        DescribePendingUnsavedWork(session_index)));
  }

  const Rom* active_rom = GetCurrentRom();
  if (active_rom != nullptr && active_rom->is_loaded() &&
      !current_project_.rom_filename.empty() &&
      !SessionCoordinator::PathsReferToSameBackingFile(
          active_rom->filename(),
          current_project_.GetAbsolutePath(current_project_.rom_filename))) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Build source mismatch: active ROM %s differs from project ROM %s. "
        "Use Project Management > Swap ROM to bind the saved copy, or reopen "
        "the project's ROM before building.",
        active_rom->filename(),
        current_project_.GetAbsolutePath(current_project_.rom_filename)));
  }
  return absl::OkStatus();
}

ProjectBuildPrepareInputs EditorManager::MakeProjectBuildPrepareInputs() const {
  ProjectBuildPrepareInputs inputs;
  inputs.project = &current_project_;
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      inputs.origin_session_id = session->session_id();
      inputs.rom_baseline = session->rom_baseline;
      inputs.native_save_completion_pending =
          session->native_save_completion_pending;
    }
  }
  inputs.origin_session_active =
      IsCurrentProjectContextOwnedBySession(inputs.origin_session_id);
  inputs.editing_source_path = NativeSaveEditingSourcePath();
  inputs.validate_readiness = [this]() {
    return ValidateProjectBuildEditorReadiness();
  };
  return inputs;
}

ProjectRunPrepareInputs EditorManager::MakeProjectRunPrepareInputs() const {
  ProjectRunPrepareInputs inputs;
  inputs.project = &current_project_;
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      inputs.origin_session_id = session->session_id();
      inputs.native_save_completion_pending =
          session->native_save_completion_pending;
    }
  }
  inputs.origin_session_active =
      IsCurrentProjectContextOwnedBySession(inputs.origin_session_id);
  inputs.editing_source_path = NativeSaveEditingSourcePath();
  inputs.build_running_for_origin =
      inputs.project != nullptr &&
      project_manager_.HasActiveProjectBuildForOrigin(inputs.origin_session_id,
                                                      inputs.project->filepath);
  inputs.validate_readiness = [this]() {
    return ValidateProjectBuildEditorReadiness();
  };
  return inputs;
}

absl::StatusOr<std::string> EditorManager::ResolveProjectBuildCommand() {
  ProjectBuildPrepareInputs inputs = MakeProjectBuildPrepareInputs();
  if (inputs.validate_readiness) {
    RETURN_IF_ERROR(inputs.validate_readiness());
  }
  if (inputs.project == nullptr) {
    return absl::FailedPreconditionError("No project open");
  }
  return ResolveConfiguredProjectBuildCommand(*inputs.project);
}

absl::StatusOr<std::string> EditorManager::ResolveProjectRunTarget() const {
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError("No project open");
  }
  return ResolveConfiguredProjectRunTargetPath(current_project_,
                                               NativeSaveEditingSourcePath());
}

ProjectWorkflowStatus EditorManager::MakeBuildStatus(
    const std::string& summary, const std::string& detail,
    ProjectWorkflowState state, const std::string& output_tail,
    bool can_cancel) const {
  return {.visible = true,
          .can_cancel = can_cancel,
          .label = "Build",
          .summary = summary,
          .detail = detail,
          .output_tail = output_tail,
          .state = state};
}

ProjectWorkflowStatus EditorManager::MakeRunStatus(
    const std::string& summary, const std::string& detail,
    ProjectWorkflowState state) const {
  return {.visible = true,
          .label = "Run",
          .summary = summary,
          .detail = detail,
          .state = state};
}

absl::StatusOr<std::string> EditorManager::RunProjectBuildCommand() {
  ASSIGN_OR_RETURN(const auto request,
                   project_manager_.PrepareProjectBuildRequest(
                       MakeProjectBuildPrepareInputs()));
  RETURN_IF_ERROR(project_manager_.StartPreparedProjectBuild(
      request, /*synchronous=*/true));
  return project_manager_.WaitForPreparedProjectBuild(request);
}

absl::Status EditorManager::BuildCurrentProject() {
  const std::string running_detail =
      "Running the configured project build command";
  UpdateBuildWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeBuildStatus("Build running", running_detail,
                      ProjectWorkflowState::kRunning, "", false));

  auto result_or = RunProjectBuildCommand();
  if (!result_or.ok()) {
    const bool unavailable =
        result_or.status().code() == absl::StatusCode::kFailedPrecondition ||
        result_or.status().code() == absl::StatusCode::kNotFound;
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus(unavailable ? "Build unavailable" : "Build failed",
                        std::string(result_or.status().message()),
                        ProjectWorkflowState::kFailure));
    toast_manager_.Show(
        absl::StrFormat("%s: %s",
                        unavailable ? "Build unavailable" : "Build failed",
                        result_or.status().message()),
        ToastType::kWarning);
    return result_or.status();
  }

  const std::string summary = *result_or;
  UpdateBuildWorkflowStatus(&status_bar_, project_management_panel_.get(),
                            MakeBuildStatus("Build succeeded", summary,
                                            ProjectWorkflowState::kSuccess));
  toast_manager_.Show(
      summary.empty() ? "Project build completed"
                      : absl::StrFormat("Project build completed: %s", summary),
      ToastType::kSuccess);
  LOG_INFO("EditorManager", "Project build completed: %s", summary.c_str());
  return absl::OkStatus();
}

void EditorManager::QueueBuildCurrentProject() {
  auto request_or = project_manager_.PrepareProjectBuildRequest(
      MakeProjectBuildPrepareInputs());
  if (!request_or.ok()) {
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus("Build unavailable",
                        std::string(request_or.status().message()),
                        ProjectWorkflowState::kFailure));
    toast_manager_.Show(
        absl::StrFormat("Build unavailable: %s", request_or.status().message()),
        ToastType::kWarning);
    return;
  }

  auto start_status = project_manager_.StartPreparedProjectBuild(
      *request_or, /*synchronous=*/false);
  if (!start_status.ok()) {
    UpdateBuildWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeBuildStatus("Build unavailable",
                        std::string(start_status.message()),
                        ProjectWorkflowState::kFailure));
    toast_manager_.Show(
        absl::StrFormat("Build unavailable: %s", start_status.message()),
        ToastType::kWarning);
    return;
  }

  UpdateBuildWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeBuildStatus("Build running",
                      "Running the configured project build command",
                      ProjectWorkflowState::kRunning, "", true));
  if (project_management_panel_) {
    project_management_panel_->SetBuildLogOutput("");
  }
  ContentRegistry::Context::SetBuildWorkflowLog("");
}

void EditorManager::CancelQueuedProjectBuild() {
  if (!active_project_context_session_id_.has_value()) {
    return;
  }
  if (!project_manager_.HasActiveProjectBuild()) {
    return;
  }
  const auto cancel_status = project_manager_.CancelProjectBuildForOwner(
      *active_project_context_session_id_, current_project_.filepath);
  if (!cancel_status.ok()) {
    return;
  }
  UpdateBuildWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeBuildStatus("Cancelling build", "Stopping the active project build",
                      ProjectWorkflowState::kRunning, "", false));
}

absl::Status EditorManager::RunCurrentProject() {
  UpdateRunWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeRunStatus("Run queued",
                    "Preparing the project output for emulator reload",
                    ProjectWorkflowState::kRunning));

  auto selection_or = project_manager_.ValidateProjectRunSelection(
      MakeProjectRunPrepareInputs());
  if (!selection_or.ok()) {
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus("Run unavailable",
                      std::string(selection_or.status().message()),
                      ProjectWorkflowState::kFailure));
    toast_manager_.Show(
        absl::StrFormat("Run unavailable: %s", selection_or.status().message()),
        ToastType::kWarning);
    return selection_or.status();
  }
  const ProjectValidatedRunSelection selection = *selection_or;
  const std::string run_target = selection.absolute_path;

  if (!current_project_.run_script.empty()) {
    const auto launch_status = project_manager_.ExecuteProjectRunLauncher(
        selection, current_project_, NativeSaveEditingSourcePath());
    if (!launch_status.ok()) {
      UpdateRunWorkflowStatus(
          &status_bar_, project_management_panel_.get(),
          MakeRunStatus("Run launcher failed",
                        std::string(launch_status.message()),
                        ProjectWorkflowState::kFailure));
      toast_manager_.Show(absl::StrFormat("Project run launcher failed: %s",
                                          launch_status.message()),
                          ToastType::kError);
      return launch_status;
    }
    AppendWorkflowHistoryEntry(
        "Run",
        MakeRunStatus("External launcher finished", run_target,
                      ProjectWorkflowState::kSuccess),
        "");
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus("External launcher finished", run_target,
                      ProjectWorkflowState::kSuccess));
    toast_manager_.Show(
        absl::StrFormat(
            "Started external run launcher for %s (emulator runtime was not "
            "reloaded inside YAZE)",
            run_target),
        ToastType::kInfo);
    return absl::OkStatus();
  }

  Rom temp_rom;
  auto load_rom_status = rom_file_manager_.LoadRom(&temp_rom, run_target);
  if (!load_rom_status.ok()) {
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus("Run load failed", std::string(load_rom_status.message()),
                      ProjectWorkflowState::kFailure));
    toast_manager_.Show(absl::StrFormat("Failed to load run target ROM: %s",
                                        load_rom_status.message()),
                        ToastType::kError);
    return load_rom_status;
  }

  RETURN_IF_ERROR(
      rom_lifecycle_.ValidateActiveProjectOrigin(selection.origin.session_id));

  const std::string loaded_hash = ComputeRomFileBytesSha256(temp_rom);
  if (loaded_hash != selection.sha256) {
    const auto status = absl::FailedPreconditionError(
        "Run target bytes changed before emulator reload");
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus("Run unavailable", std::string(status.message()),
                      ProjectWorkflowState::kFailure));
    return status;
  }

  // The built-in consumer accepts these verified cartridge bytes directly.
  // Path-only external LoadRom cannot provide transactional admission through
  // the current backend API; it must not replace a runtime before verification.
  auto reload_status = emulator_.ReloadRuntimeRom(temp_rom.vector());
  if (!reload_status.ok()) {
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus("Reload failed", std::string(reload_status.message()),
                      ProjectWorkflowState::kFailure));
    toast_manager_.Show(absl::StrFormat("Failed to reload emulator runtime: %s",
                                        reload_status.message()),
                        ToastType::kError);
    return reload_status;
  }

  if (ui_coordinator_) {
    ui_coordinator_->SetEmulatorVisible(true);
  }
  AppendWorkflowHistoryEntry("Run",
                             MakeRunStatus("Reloaded in emulator", run_target,
                                           ProjectWorkflowState::kSuccess),
                             "");
  UpdateRunWorkflowStatus(&status_bar_, project_management_panel_.get(),
                          MakeRunStatus("Reloaded in emulator", run_target,
                                        ProjectWorkflowState::kSuccess));
  toast_manager_.Show(
      absl::StrFormat("Reloaded project output in emulator: %s", run_target),
      ToastType::kInfo);
  return absl::OkStatus();
}

absl::Status EditorManager::ImportProject(const std::string& project_path) {
  // Delegate to ProjectManager for import logic
  RETURN_IF_ERROR(project_manager_.ImportProject(project_path));
  // Sync local project reference
  DetachActiveProjectContext();
  current_project_ = project_manager_.GetCurrentProject();
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      BindProjectContextToSession(session, current_project_);
      RestoreProjectContextForSession(session);
    }
  }
  SyncLayoutScopeFromCurrentProject();
  RefreshHackWorkflowBackend();
  return absl::OkStatus();
}

absl::Status EditorManager::RepairCurrentProject() {
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError("No project is currently open");
  }

  RETURN_IF_ERROR(current_project_.RepairProject());
  CaptureActiveProjectContext();
  toast_manager_.Show("Project repaired successfully",
                      editor::ToastType::kSuccess);

  return absl::OkStatus();
}

yaze::zelda3::Overworld* EditorManager::overworld() const {
  if (auto* editor_set = GetCurrentEditorSet()) {
    return editor_set->GetOverworldData();
  }
  return nullptr;
}

absl::Status EditorManager::SetCurrentRom(Rom* rom) {
  if (!rom) {
    return absl::InvalidArgumentError("Invalid ROM pointer");
  }

  // We need to find the session that owns this ROM.
  // This is inefficient but SetCurrentRom is rare.
  if (session_coordinator_) {
    for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      if (session && &session->rom == rom) {
        session_coordinator_->SwitchToSession(i);
        if (GetCurrentRom() != rom) {
          return absl::FailedPreconditionError(
              "The requested ROM session could not be activated");
        }
        // Update test manager with current ROM for ROM-dependent tests
        test::TestManager::Get().SetCurrentRom(GetCurrentRom());
        RefreshResourceLabelProvider();
        RestoreCurrentRomIdentity();
        return absl::OkStatus();
      }
    }
  }
  // If ROM wasn't found in existing sessions, treat as new session.
  // Copying an external ROM object is avoided; instead, fail.
  return absl::NotFoundError("ROM not found in existing sessions");
}

void EditorManager::ApplyDefaultBackupPolicy() {
  rom_lifecycle_.ApplyDefaultBackupPolicy(
      user_settings_.prefs().backup_before_save, "", 20, true, 14);
}

void EditorManager::CaptureCurrentRomIdentity(bool preserve_editing_source) {
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession()) {
      session->CaptureRomIdentity(preserve_editing_source);
    }
  }
  RestoreCurrentRomIdentity();
}

void EditorManager::RestoreCurrentRomIdentity() {
  rom_lifecycle_.ActivateRomIdentity(
      session_coordinator_ ? session_coordinator_->GetActiveRomSession()
                           : nullptr);
  ResetExternalRomWatch();
}

// IsRomHashMismatch() is now inline in editor_manager.h delegating to
// rom_lifecycle_.

std::vector<RomFileManager::BackupEntry> EditorManager::GetRomBackups() const {
  return rom_lifecycle_.GetRomBackups(GetCurrentRom());
}

bool EditorManager::IsRomBackupRestorePending() const {
  if (!session_coordinator_) {
    return false;
  }
  const auto* session = session_coordinator_->GetActiveRomSession();
  return session != nullptr && session->backup_restore_pending;
}

absl::Status EditorManager::RestoreRomBackup(const std::string& backup_path) {
  auto* rom = GetCurrentRom();
  if (!rom) {
    return absl::FailedPreconditionError("No ROM loaded");
  }
  if (SessionHasPendingRomWork(GetCurrentSessionIndex())) {
    return absl::FailedPreconditionError(
        "Save or discard ROM edits before restoring a backup");
  }

  const std::string original_filename = rom->filename();
  const project::ResourceLabelManager original_resource_labels =
      *rom->resource_label();
  const auto backups = rom_file_manager_.ListBackups(original_filename);
  const bool is_managed_backup =
      std::any_of(backups.begin(), backups.end(), [&](const auto& backup) {
        return SessionCoordinator::PathsReferToSameBackingFile(backup.path,
                                                               backup_path);
      });
  if (!is_managed_backup) {
    return absl::InvalidArgumentError(
        "Selected file is not a managed backup for the active ROM");
  }

  // Load the backup away from the live session. Backups may legitimately have
  // a different size when they predate a ROM expansion or shrink. Reusing the
  // ROM-replacement path restores the prior ROM bytes and backing identity if
  // rebuilding assets fails partway through.
  Rom restored_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&restored_rom, backup_path));

  if (!original_filename.empty()) {
    restored_rom.set_filename(original_filename);
  }
  RETURN_IF_ERROR(rom_lifecycle_.CheckRomOpenPolicy(&restored_rom));
  // Normal ROM backups do not copy the active `.labels` sidecar. Preserve the
  // session's loaded and in-memory resource labels instead of replacing them
  // with the usually-empty `<backup>.labels` lookup from LoadFromFile().
  *restored_rom.resource_label() = original_resource_labels;
  // Restore is intentionally staged in memory. Mark it dirty so closing or
  // autosave cannot silently treat the on-disk source as already restored.
  restored_rom.set_dirty(true);
  RETURN_IF_ERROR(
      ReplaceActiveSessionRom(std::move(restored_rom), original_filename));
  auto* restored_session = session_coordinator_->GetActiveRomSession();
  if (!restored_session) {
    return absl::InternalError(
        "ROM backup restored without an active session to stage it");
  }
  restored_session->backup_restore_pending = true;
  return absl::OkStatus();
}

absl::Status EditorManager::DiscardPendingRomBackupRestore() {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded()) {
    return absl::FailedPreconditionError("No ROM loaded");
  }
  if (!session->backup_restore_pending) {
    return absl::FailedPreconditionError("No restored backup is staged");
  }

  const size_t session_index = GetCurrentSessionIndex();
  if (session->editors.HasPendingSpriteChanges() ||
      session->editors.HasPendingGraphicsChanges() ||
      session->HasPendingGfxGroupChanges() ||
      session->editors.HasPendingScreenChanges() ||
      HasPendingDungeonChangesForSession(session_index) ||
      gfx::PaletteManager::Get().HasUnsavedChanges(&session->game_data)) {
    return absl::FailedPreconditionError(
        "Resolve pending graphics, screen, dungeon, or palette edits before "
        "discarding the restored backup");
  }

  const std::string backing_path = session->rom.filename();
  if (backing_path.empty()) {
    return absl::FailedPreconditionError("ROM has no backing file to reload");
  }

  // Load into scratch storage before touching the live session so file I/O
  // failures preserve the staged ROM. Resource labels are session work, not
  // part of normal ROM backups, so preserve them across the byte-level discard.
  const project::ResourceLabelManager resource_labels =
      *session->rom.resource_label();
  Rom backing_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&backing_rom, backing_path));
  AdmitProjectSessionPageTile16(*session, &backing_rom);
  *backing_rom.resource_label() = resource_labels;
  RETURN_IF_ERROR(
      ReplaceActiveSessionRom(std::move(backing_rom), backing_path));

  session->backup_restore_pending = false;
  session->rom.ClearDirty();
  return absl::OkStatus();
}

absl::Status EditorManager::PruneRomBackups() {
  return rom_lifecycle_.PruneRomBackups(GetCurrentRom());
}

void EditorManager::ConfirmRomWrite() {
  if (!PendingRomSaveMatchesActiveSession() ||
      !rom_lifecycle_.IsRomWriteConfirmPending()) {
    return;
  }
  rom_lifecycle_.ConfirmRomWrite();
}

void EditorManager::CancelRomWriteConfirm() {
  CancelPendingRomSave();
}

void EditorManager::ClearPendingWriteConflicts() {
  CancelPendingRomSave();
}

void EditorManager::SwitchToEditor(EditorType editor_type, bool force_visible,
                                   bool from_dialog) {
#ifdef YAZE_BUILD_AGENT_UI
  // Agent has its own activation path, including the shared experimental
  // warning. Handle it first so one user action cannot emit the warning twice.
  if (editor_type == EditorType::kAgent) {
    ShowAIAgent();
    return;
  }
#endif

  if (EditorRegistry::ShouldWarnAboutExperimentalEditor(
          editor_type, user_settings_.prefs().show_experimental_editors)) {
    toast_manager_.Show(
        absl::StrFormat(
            "%s is experimental. It remains available; enable experimental "
            "features in Settings to acknowledge this warning.",
            kEditorNames[static_cast<int>(editor_type)]),
        ToastType::kWarning);
  }

  // Fresh launch has no ROM session, so GetCurrentEditorSet() is null and
  // EditorActivator::SwitchToEditor would silently no-op (BUG-020) — that was
  // why File->Settings, the "no ROM" welcome buttons, and Tools editors did
  // nothing. Create an empty session on demand so ROM-less editors (Settings,
  // Assembly, ...) have an editor set to live in. Normal ROM loads create their
  // own session, so this only fires when the user reaches an editor first.
  if (session_coordinator_ && GetCurrentEditorSet() == nullptr) {
    session_coordinator_->CreateNewSession();
  }

  auto status = EnsureEditorAssetsLoaded(editor_type);
  if (!status.ok()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to prepare %s: %s",
                        kEditorNames[static_cast<int>(editor_type)],
                        status.message()),
        ToastType::kError);
  }

  if (current_editor_ && current_editor_->type() == EditorType::kGraphics &&
      editor_type != EditorType::kGraphics) {
    static_cast<GraphicsEditor*>(current_editor_)->FinishPixelGesture();
  }

  // Delegate all other editor switching to EditorActivator
  editor_activator_.SwitchToEditor(editor_type, force_visible, from_dialog);

  switch (editor_type) {
    case EditorType::kOverworld:
      // Show at most one migration tip per editor transition. The next visit
      // naturally advances to the more specific Tile16 tip.
      if (!feature_hint_manager_.MaybeShow(FeatureHintId::kZScreamOverworld)) {
        feature_hint_manager_.MaybeShow(FeatureHintId::kZScreamTile16);
      }
      break;
    case EditorType::kDungeon:
      feature_hint_manager_.MaybeShow(FeatureHintId::kZScreamDungeon);
      break;
    case EditorType::kScreen:
      feature_hint_manager_.MaybeShow(FeatureHintId::kZScreamScreenMap);
      break;
    default:
      break;
  }
}

void EditorManager::DismissEditorSelection() {
  if (!ui_coordinator_) {
    return;
  }
  ui_coordinator_->SetEditorSelectionVisible(false);
  ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
}

/**
 * @brief Injects dependencies into all editors within an EditorSet
 *
 * This function is called whenever a new session is created or a ROM is loaded
 * into an existing session. It configures the EditorDependencies struct with
 * pointers to all the managers and services that editors need, then applies
 * them to the editor set.
 *
 * @param editor_set The set of editors to configure
 * @param rom The ROM instance for this session
 * @param session_id The unique ID for this session
 *
 * Dependencies injected:
 * - rom: The ROM data for this session
 * - session_id: For creating session-aware card IDs
 * - card_registry: For registering and managing editor cards
 * - toast_manager: For showing user notifications
 * - popup_manager: For displaying modal dialogs
 * - shortcut_manager: For editor-specific shortcuts (future)
 * - shared_clipboard: For cross-editor data sharing (e.g. tile copying)
 * - user_settings: For accessing user preferences
 * - renderer: For graphics operations (dungeon/overworld editors)
 * - emulator: For accessing emulator functionality (music editor playback)
 */
void EditorManager::ShowProjectManagement() {
  // Menu actions can run before the next Update() frame captures drawer
  // edits. Preserve the panel's current dirty bit before rebinding it.
  CaptureActiveProjectEditingState();
  if (right_drawer_manager_) {
    // Update project panel context before showing
    if (project_management_panel_) {
      project_management_panel_->SetProject(&current_project_,
                                            IsCurrentProjectDirty());
      project_management_panel_->SetVersionManager(version_manager_);
      project_management_panel_->SetRom(GetCurrentRom());
    }
    right_drawer_manager_->ToggleDrawer(
        RightDrawerManager::DrawerType::kProject);
  }
}

void EditorManager::ShowProjectFileEditor() {
  CaptureActiveProjectEditingState();
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;

  // Preserve an existing draft for this session. Only load from disk the first
  // time this session opens the project-file editor.
  if (session && session->project_file_editor_state.initialized &&
      !session->project_file_editor_state.modified &&
      !current_project_.filepath.empty() &&
      !SessionCoordinator::PathsReferToSameBackingFile(
          session->project_file_editor_state.filepath,
          current_project_.filepath)) {
    RebaseCleanProjectFileDraft(current_project_.filepath);
  }

  if (session && session->project_file_editor_state.initialized) {
    project_file_editor_.RestoreState(session->project_file_editor_state,
                                      &current_project_);
  } else if (!current_project_.filepath.empty()) {
    auto status = project_file_editor_.LoadFile(current_project_.filepath);
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to load project file: %s", status.message()),
          ToastType::kError);
      return;
    }
  } else {
    project_file_editor_.ResetForProject(&current_project_);
  }
  // Set the project pointer for label import functionality
  project_file_editor_.SetProject(&current_project_);
  // Activate the editor window
  project_file_editor_.set_active(true);
  if (session) {
    session->project_file_editor_state = project_file_editor_.CaptureState();
  }
}

void EditorManager::ConfigureEditorDependencies(EditorSet* editor_set, Rom* rom,
                                                size_t session_id) {
  if (!editor_set) {
    return;
  }

  EditorDependencies deps;
  deps.rom = rom;
  deps.session_id = session_id;
  deps.window_manager = &window_manager_;
  deps.toast_manager = &toast_manager_;
  deps.popup_manager = popup_manager_.get();
  deps.shortcut_manager = &shortcut_manager_;
  deps.shared_clipboard = &shared_clipboard_;
  deps.user_settings = &user_settings_;
  if (session_coordinator_) {
    const auto session_index = ResolveSessionIndexById(session_id);
    if (session_index.has_value()) {
      auto* session = static_cast<RomSession*>(
          session_coordinator_->GetSession(*session_index));
      if (session) {
        deps.game_data = &session->game_data;
        if (session->project_context.has_value()) {
          deps.project = &*session->project_context;
          deps.version_manager = session->version_manager.get();
        }
      }
    }
  }
  deps.global_context = editor_context_.get();
  deps.status_bar = &status_bar_;
  deps.renderer = renderer_;
  deps.emulator = &emulator_;
  deps.layout_manager = layout_manager_.get();
  deps.custom_data = this;
  deps.project_context_provider = [this,
                                   session_id]() -> project::YazeProject* {
    return IsCurrentProjectContextOwnedBySession(session_id) ? &current_project_
                                                             : nullptr;
  };
  deps.gfx_group_workspace = editor_set->gfx_group_workspace();

  editor_set->ApplyDependencies(deps);

  if (auto* overworld =
          editor_set->GetEditorAs<OverworldEditor>(EditorType::kOverworld)) {
    overworld->SetProjectContextProvider(
        [this, session_id]() -> project::YazeProject* {
          return IsCurrentProjectContextOwnedBySession(session_id)
                     ? &current_project_
                     : nullptr;
        });
  }
  if (auto* settings_panel = editor_set->GetSettingsPanel()) {
    // Settings edit the same active project that CaptureActiveProjectContext
    // persists. Editing the session snapshot directly loses changes when the
    // next capture replaces that snapshot with current_project_.
    settings_panel->SetProjectContextProvider(
        [this, session_id]() -> project::YazeProject* {
          return IsCurrentProjectContextOwnedBySession(session_id)
                     ? &current_project_
                     : nullptr;
        },
        // Show the hash the button will write (SHA-1 or CRC32 by project).
        [this, session_id]() -> std::string {
          return IsCurrentProjectContextOwnedBySession(session_id)
                     ? rom_lifecycle_.AdoptableRomHash()
                     : std::string();
        });
    settings_panel->SetAdoptRomHashCallback(
        [this, session_id]() -> absl::Status {
          if (!IsCurrentProjectContextOwnedBySession(session_id)) {
            return absl::FailedPreconditionError(
                "ROM hash adoption requires its project session to be active.");
          }
          return AdoptCurrentRomHashForProject();
        });
    settings_panel->SetOpenMinecartTracksCallback(
        [this, session_id]() -> absl::Status {
          if (!IsCurrentProjectContextOwnedBySession(session_id)) {
            return absl::FailedPreconditionError(
                "Minecart Tracks requires its project session to be active.");
          }
          RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kDungeon));
          auto* dungeon = GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
              EditorType::kDungeon);
          if (dungeon == nullptr) {
            return absl::NotFoundError(
                "Dungeon editor is unavailable in the active project "
                "session.");
          }
          RETURN_IF_ERROR(dungeon->EnsureMinecartTrackEditorPanel());

          SwitchToEditor(EditorType::kDungeon, true);
          if (!window_manager_.OpenWindow(
                  session_id, DungeonEditorV2::kMinecartTrackEditorId)) {
            return absl::NotFoundError(
                "Minecart Tracks could not be opened in the active Dungeon "
                "editor.");
          }
          return absl::OkStatus();
        });
  }

  // If configuring the active session, update the properties panel
  if (session_id == GetCurrentSessionId()) {
    selection_properties_panel_.SetRom(rom);
  }
}

}  // namespace yaze::editor
