#include "app/editor/editor_manager_internal.h"

namespace yaze::editor {
namespace editor_manager_internal {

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

}  // namespace editor_manager_internal

using namespace editor_manager_internal;

namespace {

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

void EditorManager::SaveWorkspacePreset(const std::string& name) {
  if (name.empty()) {
    return;
  }
  workspace_manager_.SaveWorkspacePreset(name);
  if (current_project_.project_opened()) {
    auto& saved = current_project_.workspace_settings.saved_layouts;
    if (std::find(saved.begin(), saved.end(), name) == saved.end()) {
      saved.push_back(name);
    }
    current_project_.workspace_settings.last_layout_preset = name;
    MarkCurrentProjectDirty();
  }
}

void EditorManager::LoadWorkspacePreset(const std::string& name) {
  if (name.empty()) {
    return;
  }
  workspace_manager_.LoadWorkspacePreset(name);
  if (current_project_.project_opened()) {
    current_project_.workspace_settings.last_layout_preset = name;
    MarkCurrentProjectDirty();
  }
}

bool EditorManager::DeleteWorkspacePreset(const std::string& name) {
  if (name.empty()) {
    return false;
  }
  const bool deleted = workspace_manager_.DeleteWorkspacePreset(name);
  if (deleted && current_project_.project_opened()) {
    auto& saved = current_project_.workspace_settings.saved_layouts;
    saved.erase(std::remove(saved.begin(), saved.end(), name), saved.end());
    if (current_project_.workspace_settings.last_layout_preset == name) {
      current_project_.workspace_settings.last_layout_preset.clear();
    }
    MarkCurrentProjectDirty();
  }
  return deleted;
}

std::vector<std::string> EditorManager::GetWorkspacePresets() const {
  std::vector<std::string> names = workspace_manager_.workspace_presets();
  if (layout_manager_) {
    for (const auto& saved_name : layout_manager_->GetSavedLayoutNames()) {
      if (std::find(names.begin(), names.end(), saved_name) == names.end()) {
        names.push_back(saved_name);
      }
    }
  }
  for (const auto& project_saved :
       current_project_.workspace_settings.saved_layouts) {
    if (!project_saved.empty() &&
        std::find(names.begin(), names.end(), project_saved) == names.end()) {
      names.push_back(project_saved);
    }
  }
  std::sort(names.begin(), names.end());
  return names;
}

void EditorManager::ApplyLayoutPreset(const std::string& preset_name) {
  PanelLayoutPreset preset;
  if (LayoutPresets::TryGetNamedPreset(preset_name, &preset) &&
      preset.editor_type != EditorType::kUnknown) {
    const std::string target_category =
        EditorRegistry::GetEditorCategory(preset.editor_type);
    if (!target_category.empty() &&
        window_manager_.GetActiveCategory() != target_category) {
      const EditorType target_editor = preset.editor_type;
      SwitchToEditor(target_editor, /*force_visible=*/true);
      QueueDeferredAction([this, preset_name, target_category,
                           session_id = GetCurrentSessionId()] {
        if (GetCurrentSessionId() == session_id &&
            window_manager_.GetActiveCategory() == target_category) {
          layout_coordinator_.ApplyLayoutPreset(preset_name, session_id);
        }
      });
      return;
    }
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
        "AI Agent is experimental. Save a copy before testing changes.",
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
  popup_manager_->RegisterPopup(
      kDiscardAndReloadExternalRomPopupId, PopupType::kConfirmation,
      [this]() { DrawDiscardAndReloadPopup(); }, /*allow_resize=*/false);
  popup_manager_->RegisterPopup(
      kExternalRomOverwriteConfirmPopupId, PopupType::kConfirmation,
      [this]() { DrawExternalRomOverwriteConfirmPopup(); },
      /*allow_resize=*/false);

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
    DrawExternalRomReloadBanner();
    DrawExternalRomDiffWindow();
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
  if (right_drawer_manager_) {
    right_drawer_manager_->SetProposalInboxPanel(proposal_inbox_);
    right_drawer_manager_->SetOpenProposalInboxCallback(
        [this]() { OpenProposalInbox(); });
  }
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
      auto status = ReloadExternalRomNow();
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to reload ROM: %s", status.message()),
            ToastType::kError);
      }
    }
  });
  project_management_panel_->SetAutoReloadCallbacks(
      [this]() { return auto_reload_clean_on_external_change(); },
      [this](bool enabled) { SetAutoReloadCleanOnExternalChange(enabled); });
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
  dashboard_panel_->SetSnapshotProvider([this](bool refresh_expensive) {
    DashboardSnapshot snap;
    snap.running_yaze_version = YAZE_VERSION_STRING;
    const bool has_project = current_project_.project_opened();
    snap.has_project = has_project;
    if (has_project) {
      snap.project_name = current_project_.name;
      snap.project_filepath = current_project_.filepath;
      snap.project_format =
          current_project_.format == project::ProjectFormat::kYazeNative
              ? ".yaze"
              : ".zsproj";
      snap.author = current_project_.metadata.author;
      snap.description = current_project_.metadata.description;
      snap.project_version = current_project_.metadata.version;
      snap.project_yaze_version = current_project_.metadata.yaze_version;
      snap.last_modified = current_project_.metadata.last_modified;
      snap.project_dirty = IsCurrentProjectDirty();
      snap.is_private_draft =
          project::YazeProject::IsPrivateDraftDescriptorPath(
              current_project_.filepath);
      const std::string bundle_root =
          project::YazeProject::ResolveBundleRoot(current_project_.filepath);
      if (!bundle_root.empty()) {
        snap.is_bundle = true;
        snap.bundle_name =
            std::filesystem::path(bundle_root).filename().string();
      }
      snap.rom_filepath = current_project_.rom_filename;
      snap.rom_role = current_project_.rom_metadata.role;
      snap.write_policy = current_project_.rom_metadata.write_policy;
      snap.expected_hash = current_project_.rom_metadata.expected_hash;
      const std::string lock_path =
          ResolveProjectEditorLockPath(current_project_);
      snap.editor_lock_configured = !lock_path.empty();
      snap.editor_lock_path = lock_path;
      snap.editor_lock_held =
          !lock_path.empty() && project_editor_locks_.count(lock_path) > 0;
      snap.build_script = current_project_.build_script;
      snap.build_target = current_project_.build_target;
      snap.asm_entry_point = current_project_.asm_entry_point;
      snap.run_script = current_project_.run_script;
      snap.build_number = current_project_.build_number;
      snap.has_hack_manifest = current_project_.hack_manifest.loaded();
      snap.hack_manifest_name = current_project_.hack_manifest.hack_name();
      snap.is_oracle_compatible = current_project_.IsOracleCompatible();
      snap.has_z3dk_config = current_project_.HasZ3dkConfig();
      snap.z3dk_preset = current_project_.z3dk_settings.preset;
      snap.planning_file = current_project_.planning.file;
      snap.has_custom_collision =
          !current_project_.custom_collision_json.empty();
      snap.has_source_spec =
          !current_project_.graphics_sheets.source_spec.empty();
      snap.reserved_sheet_count =
          current_project_.graphics_sheets.reserved_sheets.size();
      snap.flagged_sheet_count =
          current_project_.graphics_sheets.flagged_sheets.size();
      snap.experimental_page_tile16 = current_project_.experimental_page_tile16;
      snap.proposal_inbox_available =
          proposal_inbox_ != nullptr &&
          IsCurrentProjectContextOwnedBySession(GetCurrentSessionId());
      snap.proposal_inbox_count = status_bar_.proposal_inbox_count_for_test();
    }

    Rom* rom = GetCurrentRom();
    snap.has_rom = rom != nullptr && rom->is_loaded();
    if (snap.has_rom) {
      snap.rom_filepath = rom->filename();
      snap.rom_filename = DashboardPanel::BasenameForDisplay(rom->filename());
      snap.rom_title = rom->title();
      snap.rom_size_bytes = rom->size();
      snap.rom_dirty = rom->dirty();
      snap.actual_rom_hash = GetCurrentRomHash();
      snap.actual_rom_sha1 = rom_lifecycle_.current_rom_sha1();
      snap.rom_hash_mismatch = IsRomHashMismatch();
      snap.rom_identity_mismatch = IsRomIdentityMismatch();
    }
    snap.has_pending_write_confirm = rom_lifecycle_.IsRomWriteConfirmPending();
    snap.has_external_rom_conflict = external_rom_dirty_conflict_pending_;
    snap.build_status = ContentRegistry::Context::build_workflow_status();
    snap.run_status = ContentRegistry::Context::run_workflow_status();
    snap.has_build_log = snap.build_status.visible;
    snap.open_session_count =
        session_coordinator_
            ? static_cast<int>(session_coordinator_->GetTotalSessionCount())
            : 1;

    if (refresh_expensive) {
      snap.has_build_log =
          snap.build_status.visible ||
          !ContentRegistry::Context::build_workflow_log().empty();
      if (has_project) {
        snap.missing_files = current_project_.GetMissingFiles();
        const auto report =
            project::InspectProjectCapabilities(current_project_, rom);
        snap.opted_in_tier = report.opted_in_tier;
        snap.effective_tier = report.effective_tier;
        snap.has_unopted_expansions = report.HasUnoptedDetectedExpansions();
        snap.output_rom_path =
            current_project_.ResolveConfiguredOutputRomPath();
        const std::string plan_path = current_project_.PlanningFilePath();
        if (!plan_path.empty()) {
          std::error_code ec;
          snap.has_planning_file = std::filesystem::exists(plan_path, ec);
        }
        if (version_manager_ != nullptr &&
            version_manager_->IsGitInitialized()) {
          snap.git_initialized = true;
          snap.git_head_hash = version_manager_->GetCurrentHash();
        }
      }
    }
    return snap;
  });

  DashboardActions dashboard_actions;
  dashboard_actions.on_save = [this]() {
    auto status = SaveCurrentSession(/*allow_dialogs=*/true);
    if (!status.ok()) {
      toast_manager_.Show(absl::StrFormat("Save failed: %s", status.message()),
                          ToastType::kError);
    }
  };
  dashboard_actions.on_build = [this]() {
    QueueBuildCurrentProject();
  };
  dashboard_actions.on_cancel_build = [this]() {
    CancelQueuedProjectBuild();
  };
  dashboard_actions.on_run = [this]() {
    auto status = RunCurrentProject();
    if (!status.ok()) {
      toast_manager_.Show(absl::StrFormat("Run failed: %s", status.message()),
                          ToastType::kError);
    }
  };
  dashboard_actions.on_open_project_management = [this]() {
    ShowProjectManagement();
  };
  dashboard_actions.on_edit_project_file = [this]() {
    ShowProjectFileEditor();
  };
  dashboard_actions.on_open_proposals = [this]() {
    OpenProposalInbox();
  };
  dashboard_actions.on_show_build_log = [this]() {
    window_manager_.OpenWindow("workflow.output");
    window_manager_.MarkWindowRecentlyUsed("workflow.output");
  };
  dashboard_actions.on_open_settings = [this]() {
    window_manager_.TriggerShowSettings();
  };
  dashboard_actions.on_open_project = [this]() {
    auto status = OpenProject();
    if (!status.ok() && !absl::IsCancelled(status)) {
      toast_manager_.Show(
          absl::StrFormat("Failed to open project: %s", status.message()),
          ToastType::kError);
    }
  };
  dashboard_actions.on_copied = [this](const std::string& msg) {
    toast_manager_.Show(msg, ToastType::kInfo);
  };
  dashboard_panel_->SetActions(std::move(dashboard_actions));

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

namespace {

struct CrossEditorSheetSyncState {
  const EditorSet* editor_set = nullptr;
  uint64_t last_revision = 0;
  float last_midstroke_refresh_time = -1.0f;
  bool pending_midstroke_flush = false;
};

std::unordered_map<const EditorManager*,
                   std::unordered_map<size_t, CrossEditorSheetSyncState>>&
GetCrossEditorSheetSyncStates() {
  static auto* states = new std::unordered_map<
      const EditorManager*,
      std::unordered_map<size_t, CrossEditorSheetSyncState>>();
  return *states;
}

bool OverworldMapUsesSheet(const zelda3::OverworldMap& map, uint16_t sheet_id) {
  for (int slot = 0; slot < 8; ++slot) {
    if (map.static_graphics(slot) == sheet_id) {
      return true;
    }
  }
  return map.animated_sheet() == sheet_id;
}

void SyncCrossEditorLiveSheetPreviews(const EditorManager* manager,
                                      size_t session_id, EditorSet* editors,
                                      WorkspaceWindowManager& window_manager) {
  auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
  if (!graphics) {
    return;
  }
  auto& session_states = GetCrossEditorSheetSyncStates()[manager];
  auto& sync_state = session_states[session_id];
  if (sync_state.editor_set != editors) {
    sync_state = CrossEditorSheetSyncState{};
    sync_state.editor_set = editors;
    sync_state.last_revision = graphics->sheet_edit_revision();
    return;
  }

  const uint64_t rev = graphics->sheet_edit_revision();
  const bool stroke_active = graphics->HasActivePixelStroke();
  const bool should_flush_release =
      !stroke_active && sync_state.pending_midstroke_flush;
  if (rev == sync_state.last_revision && !should_flush_release) {
    return;
  }

  if (stroke_active && !graphics->IsLivePreviewEnabled()) {
    sync_state.last_revision = rev;
    sync_state.pending_midstroke_flush = true;
    return;
  }

  const float now = TimingManager::Get().GetElapsedTime();
  constexpr float kMidstrokeSyncIntervalSec = 0.06f;
  if (stroke_active && sync_state.last_midstroke_refresh_time >= 0.0f &&
      (now - sync_state.last_midstroke_refresh_time) <
          kMidstrokeSyncIntervalSec) {
    sync_state.pending_midstroke_flush = true;
    return;
  }

  sync_state.last_revision = rev;
  sync_state.pending_midstroke_flush = stroke_active;
  sync_state.last_midstroke_refresh_time = now;

  const std::optional<uint16_t> modified_sheet =
      graphics->last_modified_sheet();

  if (auto* ow = editors->GetOverworldEditor();
      ow != nullptr && ow->overworld().is_loaded()) {
    bool any_ow_dirty = false;
    const int count = ow->overworld().materialized_map_count();
    for (int m = 0; m < count; ++m) {
      const auto* ow_map = ow->overworld().overworld_map(m);
      if (ow_map == nullptr) {
        continue;
      }
      const bool midstroke_hit =
          stroke_active && modified_sheet.has_value() &&
          OverworldMapUsesSheet(*ow_map, *modified_sheet);
      if (ow_map->SourceSheetsChanged() || midstroke_hit) {
        ow->InvalidateGraphicsCache(m);
        any_ow_dirty = true;
      }
    }
    if (any_ow_dirty) {
      // Preserve SourceSheetsChanged() on OverworldMap so DrawOverworldCanvas()
      // and OverworldEditor::Update() rebuild maps_bmp_ on the next pass, while
      // updating Tile16 preview/blockset and clearing stale sheet textures now.
      ow->SyncTile16PreviewWithGraphics().IgnoreError();
    }
  }

  if (auto* dungeon = editors->GetDungeonEditor()) {
    const int current_room = dungeon->current_room_id();
    const bool workbench_or_gfx_open =
        window_manager.IsWindowOpen(session_id,
                                    DungeonEditorV2::kRoomGraphicsId) ||
        window_manager.IsWindowOpen(session_id, "dungeon.workbench");
    dungeon->rooms().ForEachMaterialized([&](int rid, zelda3::Room& room) {
      if (!room.IsLoaded()) {
        return;
      }
      bool midstroke_hit = false;
      if (stroke_active && modified_sheet.has_value()) {
        const auto& blocks = room.blocks();
        midstroke_hit = std::find(blocks.begin(), blocks.end(),
                                  *modified_sheet) != blocks.end();
      }
      if (room.SourceSheetsChanged() || midstroke_hit) {
        room.MarkGraphicsDirty();
        const bool room_open = window_manager.IsWindowOpen(
            session_id,
            EditorManager::ProjectViewKey(
                "room", rid, EditorManager::ProjectViewMode::kFocused));
        if (rid == current_room || room_open || workbench_or_gfx_open) {
          room.PrepareForRender();
        }
      }
    });
  }
}

}  // namespace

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

  event_bus_.Subscribe<SessionClosedEvent>([this](const SessionClosedEvent& e) {
    GetCrossEditorSheetSyncStates()[this].erase(e.index);
    HandleSessionClosed(e.index);
  });

  event_bus_.Subscribe<OpenGraphicsSheetRequestEvent>(
      [this](const OpenGraphicsSheetRequestEvent& e) {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kGraphics);
        if (!loaded.ok()) {
          toast_manager_.Show(std::string(loaded.message()),
                              ToastType::kWarning);
          return;
        }
        auto* editors = GetCurrentEditorSet();
        auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
        if (!graphics) {
          return;
        }
        if (e.switch_to_graphics) {
          SwitchToEditor(EditorType::kGraphics, /*force_visible=*/true);
        }
        if (e.oosg_world.has_value()) {
          graphics->SetOosgEditWorld(*e.oosg_world);
        }
        const auto opened = graphics->OpenSheet(
            e.sheet_id, e.palette, e.source_context, e.open_pixel_editor);
        if (!opened.ok()) {
          toast_manager_.Show(std::string(opened.message()),
                              ToastType::kWarning);
          return;
        }
        if (e.open_sheet_browser) {
          window_manager_.OpenWindow(GetCurrentSessionId(),
                                     "graphics.sheet_browser_v2");
        }
      });

  event_bus_.Subscribe<OpenPalettesetRequestEvent>(
      [this](const OpenPalettesetRequestEvent& e) {
        const auto loaded = EnsureEditorAssetsLoaded(EditorType::kGraphics);
        if (!loaded.ok()) {
          toast_manager_.Show(std::string(loaded.message()),
                              ToastType::kWarning);
          return;
        }
        auto* editors = GetCurrentEditorSet();
        auto* graphics = editors ? editors->GetGraphicsEditor() : nullptr;
        if (!graphics) {
          return;
        }
        graphics->SetOnPalettesetChanged([this]() {
          auto* cur = GetCurrentEditorSet();
          if (auto* ow = cur ? cur->GetOverworldEditor() : nullptr) {
            ow->RefreshPaletteVisuals();
          }
        });
        if (e.switch_to_graphics) {
          SwitchToEditor(EditorType::kGraphics, /*force_visible=*/true);
        }
        graphics->OpenPalettesetEditor(e.overworld, e.palette_set_id);
      });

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

    SyncCrossEditorLiveSheetPreviews(this, GetCurrentSessionId(),
                                     GetCurrentEditorSet(), window_manager_);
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
  GetCrossEditorSheetSyncStates().erase(this);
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
    const bool has_explicit_startup_editor =
        !startup_editor_hint_.empty() &&
        ParseEditorTypeFromString(startup_editor_hint_).has_value();
    const bool opening_startup_file = !filename.empty();
    const bool will_show_welcome =
        welcome_mode_override_ == StartupVisibility::kShow ||
        (welcome_mode_override_ == StartupVisibility::kAuto &&
         user_settings_.prefs().show_welcome_on_startup &&
         !user_settings_.prefs().test_mode);
    // Do not pre-bind current_editor_ from sidebar_active_category when a
    // startup ROM/project is about to open or the Welcome screen is shown;
    // otherwise HasOpenEditor() short-circuits Settings > Default Editor and
    // the Editor Picker in ShowPostLoadSurface().
    if (!prefer_dashboard_only && !has_explicit_startup_editor &&
        !opening_startup_file && !will_show_welcome) {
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
  } else if (!startup_session_restore_attempted_) {
    startup_session_restore_attempted_ = true;
    RestoreSessionStateOnStartup(startup_restore_context_);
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
  agent_ui_->SetLiveEditorContextProvider([this]() -> AgentLiveEditorContext {
    AgentLiveEditorContext ctx;
    if (const auto* current = GetCurrentEditor()) {
      ctx.active_editor = EditorRegistry::GetEditorName(current->type());
      const auto snap = current->BuildContextSnapshot();
      std::string summary;
      auto append_part = [&summary](const std::string& part) {
        if (part.empty()) {
          return;
        }
        if (!summary.empty()) {
          summary += " | ";
        }
        summary += part;
      };
      if (!snap.title.empty() && snap.title != ctx.active_editor) {
        append_part(snap.title);
      }
      if (!snap.subtitle.empty()) {
        append_part(snap.subtitle);
      }
      size_t meta_added = 0;
      for (const auto& kv : snap.metadata) {
        if (meta_added >= 4 || kv.value.empty()) {
          continue;
        }
        append_part(kv.label.empty() ? kv.value : (kv.label + ": " + kv.value));
        ++meta_added;
      }
      size_t count_added = 0;
      for (const auto& kv : snap.counts) {
        if (count_added >= 3 || kv.value.empty()) {
          continue;
        }
        append_part(kv.label.empty() ? kv.value : (kv.label + ": " + kv.value));
        ++count_added;
      }
      size_t diag_added = 0;
      for (const auto& diag : snap.diagnostics) {
        if (diag_added >= 3 || diag.message.empty() ||
            diag.severity == EditorContextDiagnosticSeverity::kInfo) {
          continue;
        }
        const char* sev =
            diag.severity == EditorContextDiagnosticSeverity::kError
                ? "[ERR] "
                : "[WARN] ";
        append_part(std::string(sev) + diag.message);
        ++diag_added;
      }
      ctx.selection_summary = std::move(summary);
    }
    if (const auto* editors = GetCurrentEditorSet()) {
      if (const auto* dungeon = editors->GetDungeonEditor()) {
        const int room_id = dungeon->current_room_id();
        if (room_id >= 0) {
          ctx.active_room_id = room_id;
        }
      }
      if (const auto* ow = editors->GetOverworldEditor()) {
        const int map_id = ow->current_map_id();
        if (map_id >= 0) {
          ctx.active_map_id = map_id;
        }
      }
      if (const auto* graphics = editors->GetGraphicsEditor()) {
        ctx.active_sheet_id =
            static_cast<int>(graphics->state().current_sheet_id);
      }
    }
    return ctx;
  });
  agent_ui_->SetSettingsDirtyCallback([this]() {
    settings_dirty_ = true;
    settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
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
  auto input_config = emulator_.input_manager().GetConfig();
  input_config.ignore_imgui_text_input =
      user_settings_.prefs().emulator_force_game_input;
  emulator_.SetInputConfig(input_config);
  emulator_.set_input_config_changed_callback(
      [this](const emu::input::InputConfig& config) {
        auto& force = user_settings_.prefs().emulator_force_game_input;
        if (force != config.ignore_imgui_text_input) {
          force = config.ignore_imgui_text_input;
          settings_dirty_ = true;
          settings_dirty_timestamp_ = TimingManager::Get().GetElapsedTime();
        }
      });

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

  // 1b. Honor an explicit CLI --editor flag directly so startup does not load
  //     a different editor first only to switch away immediately afterward.
  if (!target.has_value() && !startup_editor_hint_.empty()) {
    target = ParseEditorTypeFromString(startup_editor_hint_);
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
      case 5: {  // Last Active
        target = ReadSavedProjectEditor();
        if (!target.has_value()) {
          const std::string& saved_category =
              user_settings_.prefs().sidebar_active_category;
          const EditorType from_sidebar =
              EditorRegistry::GetEditorTypeFromCategory(saved_category);
          if (from_sidebar != EditorType::kUnknown &&
              EditorRegistry::GetEditorCategory(from_sidebar) ==
                  saved_category) {
            target = from_sidebar;
          }
        }
        if (!target.has_value() && dashboard_panel_) {
          target = dashboard_panel_->MostRecentEditor();
        }
        break;
      }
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
          !editor_type_to_open.has_value() &&
          descriptor->category != WorkspaceWindowManager::kDashboardCategory) {
        window_manager_.SetActiveCategory(descriptor->category);
        applied_category_from_panel = true;
      } else if (!applied_category_from_panel &&
                 !editor_type_to_open.has_value() && descriptor &&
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
  startup_restore_context_.hints_provided = true;
  startup_restore_context_.rom_file = config.rom_file;
  startup_restore_context_.startup_editor = config.startup_editor;
  startup_restore_context_.open_panels = config.open_panels;
  startup_restore_context_.jump_to_room = config.jump_to_room;
  startup_restore_context_.jump_to_rooms = config.jump_to_rooms;
  startup_restore_context_.jump_to_map = config.jump_to_map;
  startup_restore_context_.headless = config.headless;
  startup_restore_context_.service_mode = config.service_mode;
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
  // off-category windows draw only when pinned, and stay cleanly docked beside
  // the room/map canvas without popping out a duplicate floating window.
  const bool wants_proposal_workbench =
      std::find(config.open_panels.begin(), config.open_panels.end(),
                "proposal.workbench") != config.open_panels.end();
  if (wants_proposal_workbench) {
    const size_t sid = GetCurrentSessionId();
    DockProposalWorkbench(sid, /*open_window=*/false);
    layout_coordinator_.QueueDeferredAction([this, sid]() {
      if (GetCurrentSessionId() == sid &&
          window_manager_.IsWindowOpen(sid, "proposal.workbench")) {
        DockProposalWorkbench(sid, /*open_window=*/false);
      }
    });
  }

  if (config.follow_agent_rom_updates) {
    auto_reload_clean_on_external_change_ = true;
  }

  // Handle jump targets
  if (!config.jump_to_rooms.empty()) {
    SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);
    const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
    if (loaded.ok()) {
      auto* editors = GetCurrentEditorSet();
      auto* dungeon =
          editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                  : nullptr;
      if (dungeon) {
        if (config.graphics_entrance >= 0) {
          dungeon->SetGraphicsPreviewEntrance(config.graphics_entrance);
        }
        dungeon->OpenModularRoomWorkspaces(config.jump_to_rooms,
                                           /*lightweight=*/true,
                                           /*open_selector=*/false);
      }
      if (wants_proposal_workbench) {
        const size_t sid = GetCurrentSessionId();
        const std::vector<int> rooms = config.jump_to_rooms;
        const int graphics_entrance = config.graphics_entrance;
        DockProposalWorkbench(sid, /*open_window=*/false);
        layout_coordinator_.QueueDeferredAction(
            [this, sid, rooms, graphics_entrance]() {
              EnforceProposalDungeonStartupLayout(sid, -1, rooms,
                                                  graphics_entrance);
            });
      }
    } else {
      toast_manager_.Show(std::string(loaded.message()), ToastType::kError);
    }
  } else if (config.jump_to_room >= 0) {
    const size_t sid = GetCurrentSessionId();
    if (current_project_.project_opened() &&
        IsCurrentProjectContextOwnedBySession(sid)) {
      startup_room_target_ = StartupRoomTarget{{sid, current_project_.filepath},
                                               config.jump_to_room};
    }
    if (config.graphics_entrance >= 0) {
      if (auto* editors = GetCurrentEditorSet()) {
        if (auto* dungeon =
                editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
          dungeon->SetGraphicsPreviewEntrance(config.graphics_entrance);
        }
      }
    }
    if (wants_proposal_workbench) {
      const auto loaded = EnsureEditorAssetsLoaded(EditorType::kDungeon);
      if (loaded.ok()) {
        const int target_room = config.jump_to_room;
        const int graphics_entrance = config.graphics_entrance;
        EnforceProposalDungeonStartupLayout(sid, target_room, {},
                                            graphics_entrance);
        layout_coordinator_.QueueDeferredAction(
            [this, sid, target_room, graphics_entrance]() {
              EnforceProposalDungeonStartupLayout(sid, target_room, {},
                                                  graphics_entrance);
            });
      } else {
        toast_manager_.Show(std::string(loaded.message()), ToastType::kError);
      }
    } else {
      event_bus_.Publish(
          JumpToRoomRequestEvent::Create(config.jump_to_room, sid));
      if (config.graphics_entrance >= 0) {
        auto* editors = GetCurrentEditorSet();
        auto* dungeon =
            editors
                ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                : nullptr;
        if (dungeon)
          dungeon->SetGraphicsPreviewEntrance(config.graphics_entrance);
      }
    }
  }
  if (config.jump_to_map >= 0) {
    // The navigation handler loads project assets before validating the target
    // against the editor's displayed capacity (including project Lyra maps).
    event_bus_.Publish(JumpToMapRequestEvent::Create(config.jump_to_map,
                                                     GetCurrentSessionId()));
  }

  if (!startup_session_restore_attempted_) {
    startup_session_restore_attempted_ = true;
    StartupRestoreContext restore_ctx;
    restore_ctx.hints_provided = true;
    restore_ctx.rom_file = config.rom_file;
    restore_ctx.startup_editor = config.startup_editor;
    restore_ctx.open_panels = config.open_panels;
    restore_ctx.jump_to_room = config.jump_to_room;
    restore_ctx.jump_to_rooms = config.jump_to_rooms;
    restore_ctx.jump_to_map = config.jump_to_map;
    restore_ctx.headless = config.headless;
    restore_ctx.service_mode = config.service_mode;
    RestoreSessionStateOnStartup(restore_ctx);
  }
}

}  // namespace yaze::editor
