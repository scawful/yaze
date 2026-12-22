#include "app/editor/editor_manager_internal.h"

#include "app/editor/editor_manager_bring_in.h"
#include "app/editor/shell/dialogs/new_project_dialog.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/rom_hash.h"

namespace yaze::editor {

using namespace editor_manager_internal;

bool EditorManager::ActivateExistingSessionForOpen(
    const std::string& filename) {
  if (!session_coordinator_ || filename.empty() ||
      pending_project_open_transition_ ||
      project_manager_.IsPendingRomSelection()) {
    return false;
  }
  std::string_view trimmed_filename = filename;
  while (trimmed_filename.size() > 1 && trimmed_filename.back() == '/') {
    trimmed_filename.remove_suffix(1);
  }
  const bool is_project = absl::EndsWith(trimmed_filename, ".yaze") ||
                          absl::EndsWith(trimmed_filename, ".zsproj") ||
                          absl::EndsWith(trimmed_filename, ".yazeproj");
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
                SessionCoordinator::ProjectPathsReferToSameProject(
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

  std::string_view trimmed_open_target = filename;
  while (trimmed_open_target.size() > 1 && trimmed_open_target.back() == '/') {
    trimmed_open_target.remove_suffix(1);
  }
  if (absl::EndsWith(trimmed_open_target, ".yaze") ||
      absl::EndsWith(trimmed_open_target, ".zsproj") ||
      absl::EndsWith(trimmed_open_target, ".yazeproj")) {
    const std::string normalized_project_target(trimmed_open_target);
    staged_project_open_attention_.reset();
    pending_project_open_attention_.reset();
    if (popup_manager_) {
      popup_manager_->Hide(PopupID::kProjectNeedsAttention);
    }
    // Parse first so a failed project open cannot destroy the active session's
    // working context. Detach only when the incoming project is ready.
    project::YazeProject incoming_project;
    RETURN_IF_ERROR(incoming_project.Open(normalized_project_target));
    if (!incoming_project.rom_filename.empty()) {
      RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
          incoming_project.rom_filename));
    }
    const std::optional<size_t> previous_session_id =
        active_project_context_session_id_;
    pending_project_open_transition_ = true;
    pending_project_open_previous_session_id_ = previous_session_id;
    current_project_open_target_path_ = normalized_project_target;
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
  const bool page_tile16 =
      template_name == NewProjectDialog::kPageTile16Template;
  RETURN_IF_ERROR(project_manager_.CreateNewProject(
      page_tile16 ? "Yaze Expanded" : template_name));
  project_manager_.GetCurrentProject().experimental_page_tile16 = page_tile16;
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
  const auto layout =
      rom::InspectLyraLayout(session->rom.data(), session->rom.size());
  if (!pending_project.experimental_page_tile16 &&
      layout.presence == rom::LyraLayoutPresence::kValid &&
      layout.revision == 5) {
    project_manager_.CancelPendingProject();
    return absl::FailedPreconditionError(
        "This ROM uses revision 5 terrain. Choose Yaze Expanded • Revision 5 "
        "(Experimental) to create a project for it.");
  }
  if (pending_project.experimental_page_tile16) {
    if (layout.presence != rom::LyraLayoutPresence::kValid ||
        layout.revision != 5) {
      project_manager_.CancelPendingProject();
      return absl::FailedPreconditionError(
          "Revision 5 terrain requires a valid revision 5 ROM. Choose a "
          "matching template or select a different ROM.");
    }
    pending_project.rom_metadata.expected_hash =
        util::ComputeSha1Hex(session->rom.data(), session->rom.size());
  }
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
  RomLifecycleManager::AdmitProjectPageTile16(current_project_, &session->rom);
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
  return ReloadProjectRomImpl(RomReloadMode::kRefuseUnsaved);
}

absl::Status EditorManager::ReloadProjectRomImpl(RomReloadMode mode) {
  const bool discard_unsaved = mode == RomReloadMode::kDiscardUnsaved;
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded()) {
    return absl::FailedPreconditionError("No active project ROM to reload");
  }
  if (!discard_unsaved && (!current_project_.project_opened() ||
                           current_project_.rom_filename.empty())) {
    return absl::FailedPreconditionError("No active project ROM to reload");
  }
  const std::string reload_path = (current_project_.project_opened() &&
                                   !current_project_.rom_filename.empty())
                                      ? current_project_.rom_filename
                                      : session->rom.filename();
  if (reload_path.empty()) {
    return absl::FailedPreconditionError("No active project ROM to reload");
  }
  if (mode == RomReloadMode::kRefuseUnsaved &&
      (SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
       session->editors.HasPendingProjectDraftChanges() ||
       session->project_dirty)) {
    return absl::FailedPreconditionError(
        "Save or discard ROM or project edits before reloading from disk");
  }

  RETURN_IF_ERROR(session_coordinator_->CheckBackingFileAvailable(
      reload_path, session->session_id()));
  Rom replacement_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&replacement_rom, reload_path));
  if (mode == RomReloadMode::kUnsavedRoomsHeld) {
    // Another writer can save between planning the room merge and loading
    // this replacement. Only adopt the exact file that was reviewed.
    const auto review = SavedFileChangesPage();
    if (!review ||
        ComputeRomFileBytesSha256(replacement_rom) != review->disk_sha256) {
      return absl::AbortedError(
          "The saved file changed during review. Review the latest rooms "
          "before saving again.");
    }
  }
  replacement_rom.ClearDirty();
  AdmitProjectSessionPageTile16(*session, &replacement_rom);
  RETURN_IF_ERROR(rom_lifecycle_.CheckRomOpenPolicy(&replacement_rom));

  std::optional<project::YazeProject> previous_project_context;
  std::string adopted_rom_hash;
  std::string adopted_rom_sha1;
  std::string adopted_rom_crc32;
  std::string previous_expected_hash;
  std::string adopted_spec_sha1;
  if (current_project_.project_opened() &&
      current_project_.rom_metadata.adopt_hash_on_open) {
    project::YazeProject candidate = current_project_;
    previous_expected_hash = candidate.rom_metadata.expected_hash;
    const auto hashes = util::ComputeRomIdentityHashes(replacement_rom.data(),
                                                       replacement_rom.size());
    adopted_rom_crc32 = hashes.crc32;
    const std::string record = project::RomHashToRecordOnOpen(
        candidate.rom_metadata.expected_hash, hashes.sha1, hashes.crc32);
    if (!record.empty() && record != candidate.rom_metadata.expected_hash) {
      adopted_rom_hash = record;
      candidate.rom_metadata.expected_hash = record;
      // The hash on record kept the new file from being admitted above. Try
      // again with the one this reload is about to record.
      if (!replacement_rom.experimental_page_tile16() &&
          active_project_context_session_id_ == session->session_id() &&
          session->project_context.has_value()) {
        RomLifecycleManager::AdmitProjectPageTile16(candidate,
                                                    &replacement_rom);
      }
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

  auto replace_status =
      ReplaceActiveSessionRom(std::move(replacement_rom), reload_path);
  if (!replace_status.ok()) {
    if (previous_project_context.has_value()) {
      if (auto* rollback_session =
              session_coordinator_->GetActiveRomSession()) {
        rollback_session->project_context = *previous_project_context;
      }
    }
    return replace_status;
  }

  if (discard_unsaved) {
    if (auto* reloaded_session = session_coordinator_->GetActiveRomSession()) {
      reloaded_session->rom.ClearDirty();
      reloaded_session->backup_restore_pending = false;
      reloaded_session->project_dirty = false;
      reloaded_session->editors.DiscardPlanningProjectDraft();
      if (current_project_.project_opened()) {
        project_file_editor_.ResetForProject(&current_project_);
      }
      reloaded_session->project_file_editor_state =
          project_file_editor_.CaptureState();
    }
    if (project_management_panel_) {
      project_management_panel_->SetProjectDirty(false);
    }
    rom_lifecycle_.ResetPendingSaveState();
    gfx::PaletteManager::Get().DiscardAllChanges();
  }

  if (!adopted_rom_hash.empty() || !adopted_spec_sha1.empty()) {
    if (!current_project_.filepath.empty() &&
        !current_project_.CheckDescriptorUnchangedOnDisk().ok()) {
      (void)current_project_.RefreshDescriptorBaselineFromDisk();
    }
    bool rom_descriptor_updated = false;
    if (!adopted_rom_hash.empty()) {
      if (!current_project_.filepath.empty() &&
          current_project_.format == project::ProjectFormat::kYazeNative &&
          std::filesystem::exists(current_project_.filepath)) {
        auto st = current_project_.UpdateDescriptorKeyOnDisk(
            "rom", "expected_hash", adopted_rom_hash);
        if (st.ok()) {
          current_project_.rom_metadata.expected_hash = adopted_rom_hash;
          rom_descriptor_updated = true;
        } else {
          LOG_WARN("EditorManager",
                   "Reload ROM expected_hash update skipped: %s",
                   std::string(st.message()).c_str());
        }
      } else {
        current_project_.rom_metadata.expected_hash = adopted_rom_hash;
        if (current_project_.Save().ok()) {
          rom_descriptor_updated = true;
        }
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
    std::string old_manifest_sha1;
    std::string new_manifest_sha1;
    if (adopted_rom_sha1.size() == 40 && !current_project_.filepath.empty()) {
      const auto bundle =
          std::filesystem::path(current_project_.filepath).parent_path();
      if (bundle.extension() == ".yazeproj" &&
          std::filesystem::exists(bundle / "manifest.json")) {
        old_manifest_sha1 = project::ReadBundleManifestRomSha1(bundle);
        new_manifest_sha1 = old_manifest_sha1;
        if (project::UpdateBundleManifestRomChecksum(bundle, adopted_rom_sha1)
                .ok()) {
          new_manifest_sha1 = adopted_rom_sha1;
        }
      }
    }
    if (rom_descriptor_updated || old_manifest_sha1 != new_manifest_sha1) {
      RecordGuiRomAdoptionLedger(
          current_project_.filepath, reload_path, previous_expected_hash,
          current_project_.rom_metadata.expected_hash, old_manifest_sha1,
          new_manifest_sha1, adopted_rom_crc32,
          "gui: adopt_hash_on_open (reload)");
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
  if (mode != RomReloadMode::kUnsavedRoomsHeld)
    toast_manager_.Show("Reloaded project ROM from disk", ToastType::kSuccess);
  return absl::OkStatus();
}

void EditorManager::ResetExternalRomWatch() {
  CloseSavedFileChanges();
  if (external_rom_change_noticed_) {
    status_bar_.ClearNotification();
    external_rom_change_noticed_ = false;
    // A staged app update can reclaim the notification on its next poll.
    local_update_ready_ = false;
  }
  external_rom_dirty_conflict_pending_ = false;
  kept_external_rom_overwrite_prompt_pending_ = false;
  allow_external_rom_overwrite_once_ = false;
  approved_external_rom_disk_sha256_.clear();
  approved_external_rom_overwrite_path_.clear();
  pending_external_rom_overwrite_confirm_ = false;
  pending_external_rom_disk_sha256_.clear();
  pending_external_rom_overwrite_path_.clear();
  pending_external_rom_save_target_ = ExternalRomOverwriteSaveTarget::kNone;
  pending_external_rom_save_as_filename_.reset();
  suppressed_external_rom_sha256_.clear();
  kept_external_rom_sha256_.clear();
  show_external_rom_diff_ = false;
  external_rom_diff_path_.clear();
  external_rom_diff_disk_sha256_.clear();
  external_rom_diff_error_.clear();
  external_rom_diff_ranges_.clear();
  external_rom_diff_total_bytes_ = 0;
  external_rom_diff_disk_size_ = 0;
  external_rom_diff_memory_size_ = 0;
  external_rom_diff_disk_bytes_.clear();
  watched_rom_path_.clear();
  has_watched_rom_fingerprint_ = false;
}

void EditorManager::PollExternalRomChangeForTest() {
  last_rom_poll_time_ = std::chrono::steady_clock::time_point{};
  PollExternalRomChange();
}

std::pair<std::string, std::string> EditorManager::BuildLiveSyncStatusSegment()
    const {
  if (!auto_reload_clean_on_external_change_) {
    return {"Auto-Reload", "Off"};
  }
  if (HasUnsavedWorkForExternalReload()) {
    return {"Live Sync", "Paused (Unsaved)"};
  }
  return {"Live Sync", "Watching"};
}

void EditorManager::UpdateLiveSyncStatusBarSegment() {
  auto* rom = GetCurrentRom();
  if (!rom || !rom->is_loaded()) {
    return;
  }
  const auto [key, value] = BuildLiveSyncStatusSegment();
  StatusBarSegmentOptions sync_opts;
  if (!auto_reload_clean_on_external_change_) {
    sync_opts.tooltip =
        "Live Sync auto-reload is off (external ROM changes prompt before "
        "reloading). Click to enable.";
  } else if (HasUnsavedWorkForExternalReload()) {
    sync_opts.tooltip =
        "Live Sync auto-reload is paused while you have unsaved edits. Save "
        "or discard edits to resume, or click to turn Auto-Reload off.";
  } else {
    sync_opts.tooltip =
        "Live Sync is watching the backing ROM on disk and auto-reloads clean "
        "revisions. Click to turn Auto-Reload off.";
  }
  sync_opts.on_click = [this]() {
    const bool next_enabled = !auto_reload_clean_on_external_change();
    SetAutoReloadCleanOnExternalChange(next_enabled);
    if (next_enabled && external_rom_change_noticed_ &&
        !HasUnsavedWorkForExternalReload() &&
        !HasPendingUnsavedSessionAction()) {
      QueueDeferredAction([this]() {
        if (auto_reload_clean_on_external_change() &&
            !HasUnsavedWorkForExternalReload() &&
            !HasPendingUnsavedSessionAction()) {
          const auto st = ReloadExternalRomNow();
          if (st.ok()) {
            toast_manager_.Show("Updated by agent", ToastType::kInfo);
          } else {
            toast_manager_.Show(std::string(st.message()), ToastType::kError);
          }
        }
      });
    }
  };
  status_bar_.SetCustomSegment(key, value, std::move(sync_opts));
}

bool EditorManager::HasUnsavedWorkForExternalReload() const {
  if (!session_coordinator_) {
    return false;
  }
  const auto* session = session_coordinator_->GetActiveRomSession();
  if (!session) {
    return false;
  }
  return SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
         session->editors.HasPendingProjectDraftChanges() ||
         session->project_dirty || IsCurrentProjectDirty() ||
         HasPendingRomSaveConfirmation();
}

void EditorManager::KeepExternalRomEdits() {
  CloseSavedFileChanges();
  const bool had_conflict =
      external_rom_dirty_conflict_pending_ || external_rom_change_noticed_;
  if (session_coordinator_) {
    if (auto* session = session_coordinator_->GetActiveRomSession();
        session && session->rom.is_loaded() &&
        !session->rom.filename().empty()) {
      std::error_code ec;
      const std::filesystem::path rom_path(session->rom.filename());
      auto disk_sha = core::ComputeSourceArtifactFileSha256(rom_path);
      if (disk_sha.ok()) {
        suppressed_external_rom_sha256_ = *disk_sha;
      } else {
        const auto mtime = std::filesystem::last_write_time(rom_path, ec);
        const auto size = std::filesystem::file_size(rom_path, ec);
        suppressed_external_rom_sha256_ = absl::StrFormat(
            "%lld:%llu",
            static_cast<long long>(mtime.time_since_epoch().count()),
            static_cast<unsigned long long>(size));
      }
    }
  }
  if (had_conflict && !suppressed_external_rom_sha256_.empty()) {
    kept_external_rom_overwrite_prompt_pending_ = true;
    kept_external_rom_sha256_ = suppressed_external_rom_sha256_;
  }
  external_rom_dirty_conflict_pending_ = false;
  show_external_rom_diff_ = false;
  if (external_rom_change_noticed_) {
    status_bar_.ClearNotification();
    external_rom_change_noticed_ = false;
  }
}

absl::Status EditorManager::ReloadExternalRomNow() {
  return ReloadExternalRomNowImpl(RomReloadMode::kRefuseUnsaved);
}

absl::Status EditorManager::DiscardAndReloadExternalRomNow() {
  return ReloadExternalRomNowImpl(RomReloadMode::kDiscardUnsaved);
}

absl::Status EditorManager::ReloadExternalRomNowImpl(RomReloadMode mode) {
  std::optional<DungeonEditorV2::RoomViewportZoomSnapshot> snapshot;
  std::optional<OverworldEditor::ViewportSnapshot> ow_snapshot;
  if (auto* editors = GetCurrentEditorSet()) {
    if (auto* dungeon =
            editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
      snapshot = dungeon->CaptureRoomViewportSnapshot();
    }
    if (auto* overworld =
            editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)) {
      ow_snapshot = overworld->CaptureViewportSnapshot();
    }
  }
  const absl::Status status = ReloadProjectRomImpl(mode);
  if (!status.ok()) {
    return status;
  }
  if (auto* editors = GetCurrentEditorSet()) {
    if (snapshot.has_value()) {
      if (auto* dungeon =
              editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
        dungeon->RestoreRoomViewportSnapshot(*snapshot);
      }
    }
    if (auto* overworld =
            editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)) {
      if (ow_snapshot.has_value()) {
        overworld->RestoreViewportSnapshot(*ow_snapshot);
      }
      overworld->SyncProjectGraphicsPreview(/*force=*/true).IgnoreError();
    }
  }
  project_asset_watcher_.RefreshBaseline();
  return absl::OkStatus();
}

void EditorManager::RequestDiscardExternalRomReload() {
  if (HasUnsavedWorkForExternalReload()) {
    if (popup_manager_) {
      popup_manager_->Show(kDiscardAndReloadExternalRomPopupId);
    } else {
      toast_manager_.Show(
          "Save or discard unsaved edits before reloading from disk",
          ToastType::kWarning);
    }
    return;
  }
  const absl::Status status = DiscardAndReloadExternalRomNow();
  if (!status.ok()) {
    toast_manager_.Show(std::string(status.message()), ToastType::kError);
  }
}

absl::Status EditorManager::ShowExternalRomDiff() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session || !session->rom.is_loaded() ||
      session->rom.filename().empty()) {
    return absl::FailedPreconditionError(
        "No loaded ROM with an on-disk backing file to compare");
  }
  const std::string& rom_path = session->rom.filename();
  Rom disk_rom;
  const absl::Status load_status =
      rom_file_manager_.LoadRom(&disk_rom, rom_path);
  external_rom_diff_path_ = rom_path;
  external_rom_diff_disk_sha256_.clear();
  external_rom_diff_error_.clear();
  external_rom_diff_ranges_.clear();
  external_rom_diff_total_bytes_ = 0;
  external_rom_diff_disk_size_ = 0;
  external_rom_diff_memory_size_ = session->rom.vector().size();
  external_rom_diff_disk_bytes_.clear();
  if (!load_status.ok()) {
    external_rom_diff_error_ = std::string(load_status.message());
    return load_status;
  }
  if (auto disk_sha = core::ComputeSourceArtifactFileSha256(rom_path);
      disk_sha.ok()) {
    external_rom_diff_disk_sha256_ = *disk_sha;
  }
  const auto diff =
      yaze::rom::ComputeDiffRanges(disk_rom.vector(), session->rom.vector());
  external_rom_diff_disk_bytes_ = std::move(disk_rom.mutable_vector());
  external_rom_diff_disk_size_ = external_rom_diff_disk_bytes_.size();
  external_rom_diff_ranges_ = diff.ranges;
  external_rom_diff_total_bytes_ = diff.total_bytes_changed;
  show_external_rom_diff_ = true;
  return absl::OkStatus();
}

bool EditorManager::HasExternalRomConflictForDestination(
    const std::string& dest_path) const {
  const auto* session = session_coordinator_
                            ? session_coordinator_->GetActiveRomSession()
                            : nullptr;
  if (dest_path.empty() || !session || !session->rom.is_loaded() ||
      session->rom.filename().empty() || !session->rom_baseline ||
      session->rom_baseline->backing_sha256.empty()) {
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::exists(dest_path, ec) || ec) {
    return false;  // A brand-new file cannot hide another writer's revision.
  }
  const bool same_file =
      std::filesystem::equivalent(dest_path, session->rom.filename(), ec);
  if (ec || !same_file) {
    return false;
  }
  const auto disk_sha = core::ComputeSourceArtifactFileSha256(dest_path);
  // An unreadable existing file cannot be proven unchanged.
  return !disk_sha.ok() || *disk_sha != session->rom_baseline->backing_sha256;
}

bool EditorManager::IsExternalRomOverwriteApprovedForDisk(
    const std::string& path) const {
  if (!allow_external_rom_overwrite_once_ ||
      approved_external_rom_disk_sha256_.empty() ||
      approved_external_rom_overwrite_path_.empty() || path.empty()) {
    return false;
  }
  std::error_code ec;
  const bool same_path =
      path == approved_external_rom_overwrite_path_ ||
      (std::filesystem::equivalent(path, approved_external_rom_overwrite_path_,
                                   ec) &&
       !ec);
  if (!same_path) {
    return false;
  }
  const auto disk_sha = core::ComputeSourceArtifactFileSha256(path);
  // A second external write (or unreadable disk file) voids the approval.
  return disk_sha.ok() && *disk_sha == approved_external_rom_disk_sha256_;
}

bool EditorManager::ShouldPromptBeforeExternalRomOverwrite() const {
  const auto* session = session_coordinator_
                            ? session_coordinator_->GetActiveRomSession()
                            : nullptr;
  if (!session || !session->rom.is_loaded() ||
      session->rom.filename().empty()) {
    return false;
  }
  const std::string& rom_path = session->rom.filename();
  const bool has_baseline =
      session->rom_baseline && !session->rom_baseline->backing_sha256.empty();
  // With a verified baseline, the disk itself is the authority; the watcher
  // flags may lag a write that landed after the last poll.
  const bool conflict = has_baseline
                            ? HasExternalRomConflictForDestination(rom_path)
                            : (kept_external_rom_overwrite_prompt_pending_ ||
                               external_rom_dirty_conflict_pending_);
  return conflict && !IsExternalRomOverwriteApprovedForDisk(rom_path);
}

absl::Status EditorManager::RequireExternalRomOverwriteConfirmation(
    const std::string& dest_path, bool allow_dialogs,
    ExternalRomOverwriteSaveTarget target) {
  pending_external_rom_overwrite_confirm_ = true;
  pending_external_rom_save_target_ = target;
  pending_external_rom_overwrite_path_ = dest_path;
  pending_external_rom_disk_sha256_.clear();
  if (!dest_path.empty()) {
    if (auto disk_sha = core::ComputeSourceArtifactFileSha256(dest_path);
        disk_sha.ok()) {
      pending_external_rom_disk_sha256_ = *disk_sha;
    }
  }
  if (allow_dialogs && popup_manager_) {
    popup_manager_->Show(kExternalRomOverwriteConfirmPopupId);
    return absl::CancelledError(
        "Confirmation required before overwriting newer on-disk ROM revision");
  }
  return absl::FailedPreconditionError(
      "Newer on-disk ROM revision would be overwritten; confirm overwrite in "
      "the editor");
}

absl::Status EditorManager::CheckExternalRomOverwriteAtDestination(
    const std::string& dest_path, bool allow_dialogs,
    ExternalRomOverwriteSaveTarget target,
    const std::optional<std::string>& save_as_filename) {
  if (!HasExternalRomConflictForDestination(dest_path) ||
      IsExternalRomOverwriteApprovedForDisk(dest_path)) {
    return absl::OkStatus();
  }
  pending_external_rom_save_as_filename_ = save_as_filename;
  return RequireExternalRomOverwriteConfirmation(dest_path, allow_dialogs,
                                                 target);
}

absl::Status EditorManager::CheckExternalRomOverwriteBeforeSave(
    bool allow_dialogs, ExternalRomOverwriteSaveTarget target) {
  if (!ShouldPromptBeforeExternalRomOverwrite()) {
    return absl::OkStatus();
  }
  const auto* session = session_coordinator_
                            ? session_coordinator_->GetActiveRomSession()
                            : nullptr;
  const std::string dest_path =
      (session && session->rom.is_loaded()) ? session->rom.filename() : "";
  return RequireExternalRomOverwriteConfirmation(dest_path, allow_dialogs,
                                                 target);
}

void EditorManager::ConfirmOverwriteExternalRomSave() {
  pending_external_rom_overwrite_confirm_ = false;
  // Bind the approval to the exact destination path and disk revision captured
  // when the overwrite dialog opened, not whatever is on disk at click time.
  approved_external_rom_overwrite_path_ =
      std::move(pending_external_rom_overwrite_path_);
  approved_external_rom_disk_sha256_ =
      std::move(pending_external_rom_disk_sha256_);
  pending_external_rom_overwrite_path_.clear();
  pending_external_rom_disk_sha256_.clear();
  allow_external_rom_overwrite_once_ =
      !approved_external_rom_overwrite_path_.empty() &&
      !approved_external_rom_disk_sha256_.empty();
  if (popup_manager_) {
    popup_manager_->Hide(kExternalRomOverwriteConfirmPopupId);
  }
}

void EditorManager::CancelOverwriteExternalRomSave() {
  pending_external_rom_overwrite_confirm_ = false;
  allow_external_rom_overwrite_once_ = false;
  approved_external_rom_disk_sha256_.clear();
  approved_external_rom_overwrite_path_.clear();
  pending_external_rom_disk_sha256_.clear();
  pending_external_rom_overwrite_path_.clear();
  pending_external_rom_save_target_ = ExternalRomOverwriteSaveTarget::kNone;
  pending_external_rom_save_as_filename_.reset();
  if (popup_manager_) {
    popup_manager_->Hide(kExternalRomOverwriteConfirmPopupId);
  }
}

void EditorManager::ConsumeExternalRomOverwriteApproval() {
  kept_external_rom_overwrite_prompt_pending_ = false;
  allow_external_rom_overwrite_once_ = false;
  approved_external_rom_disk_sha256_.clear();
  approved_external_rom_overwrite_path_.clear();
  pending_external_rom_overwrite_confirm_ = false;
  pending_external_rom_disk_sha256_.clear();
  pending_external_rom_overwrite_path_.clear();
  pending_external_rom_save_target_ = ExternalRomOverwriteSaveTarget::kNone;
  pending_external_rom_save_as_filename_.reset();
  kept_external_rom_sha256_.clear();
  external_rom_dirty_conflict_pending_ = false;
  suppressed_external_rom_sha256_.clear();
  has_watched_rom_fingerprint_ = false;
  if (external_rom_change_noticed_) {
    status_bar_.ClearNotification();
    external_rom_change_noticed_ = false;
  }
}

void EditorManager::DrawExternalRomReloadBanner() {
  if (!external_rom_change_noticed_ || !session_coordinator_) {
    return;
  }
  const auto* session = session_coordinator_->GetActiveRomSession();
  if (!session || !session->rom.is_loaded()) {
    return;
  }
  if (ImGui::GetCurrentContext() == nullptr ||
      !ImGui::GetCurrentContext()->WithinFrameScope) {
    return;
  }
  const int frame = ImGui::GetFrameCount();
  if (last_external_banner_frame_ == frame) {
    return;
  }
  last_external_banner_frame_ = frame;

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  if (!vp) {
    return;
  }
  const float left_inset = GetLeftLayoutOffset();
  const float right_inset = GetRightLayoutOffset();
  const float host_w =
      std::max(gui::ScaledPx(360.0f), vp->WorkSize.x - left_inset -
                                          right_inset - gui::ScaledPx(16.0f));
  ImGui::SetNextWindowPos(
      ImVec2(vp->WorkPos.x + left_inset + gui::ScaledPx(8.0f),
             vp->WorkPos.y + gui::ScaledPx(4.0f)),
      ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(host_w, 0.0f), ImGuiCond_Always);

  constexpr ImGuiWindowFlags kHostFlags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;

  gui::StyleVarGuard host_padding(
      ImGuiStyleVar_WindowPadding,
      ImVec2(gui::ScaledPx(4.0f), gui::ScaledPx(4.0f)));
  gui::StyleColorGuard host_bg(ImGuiCol_WindowBg,
                               gui::GetSurfaceContainerHighVec4());
  if (ImGui::Begin("##ExternalRomReloadBannerHost", nullptr, kHostFlags)) {
    const auto accent = external_rom_dirty_conflict_pending_
                            ? gui::GetWarningColor()
                            : gui::GetInfoColor();
    gui::StyleColorGuard child_colors(
        {{ImGuiCol_ChildBg, gui::GetSurfaceContainerVec4()},
         {ImGuiCol_Border, accent}});
    if (ImGui::BeginChild("##ExternalRomReloadBanner", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse)) {
      gui::StatusBadge(external_rom_dirty_conflict_pending_ ? "DISK CONFLICT"
                                                            : "DISK UPDATED",
                       external_rom_dirty_conflict_pending_
                           ? gui::ButtonType::Warning
                           : gui::ButtonType::Info);
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      gui::ColoredText(external_rom_dirty_conflict_pending_ ? ICON_MD_WARNING
                           " New revision on disk while you have unsaved edits."
                                                            : ICON_MD_SYNC
                           " ROM updated on disk.",
                       accent);

      const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
      const float gap_x = ImGui::GetStyle().ItemSpacing.x;
      const float buttons_w =
          ImGui::CalcTextSize("Bring in...").x + pad_x + gap_x +
          ImGui::CalcTextSize("Keep my edits").x + pad_x + gap_x +
          ImGui::CalcTextSize("Discard and reload...").x + pad_x + gap_x +
          ImGui::CalcTextSize("Show diff").x + pad_x;
      const float row_right =
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
      if (ImGui::GetItemRectMax().x + gap_x + buttons_w <= row_right) {
        ImGui::SameLine();
      }

      if (ImGui::Button("Bring in...##ExternalBannerBringIn")) {
        QueueDeferredAction([this]() {
          const absl::Status st = OpenSavedFileChanges();
          if (!st.ok()) {
            toast_manager_.Show(std::string(st.message()), ToastType::kError);
          }
        });
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Take the new rooms and keep your unsaved edits.");
      }
      ImGui::SameLine();
      if (ImGui::Button("Keep my edits##ExternalBannerKeep")) {
        QueueDeferredAction([this]() { KeepExternalRomEdits(); });
      }
      ImGui::SameLine();
      if (gui::ColoredButton("Discard and reload...##ExternalBannerReload",
                             external_rom_dirty_conflict_pending_
                                 ? gui::ButtonType::Warning
                                 : gui::ButtonType::Info)) {
        QueueDeferredAction([this]() { RequestDiscardExternalRomReload(); });
      }
      ImGui::SameLine();
      if (ImGui::Button("Show diff##ExternalBannerDiff")) {
        QueueDeferredAction([this]() {
          const absl::Status st = ShowExternalRomDiff();
          if (!st.ok()) {
            toast_manager_.Show(std::string(st.message()), ToastType::kError);
          }
        });
      }
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

void EditorManager::DrawExternalRomDiffWindow() {
  if (!show_external_rom_diff_) {
    return;
  }
  if (ImGui::GetCurrentContext() == nullptr ||
      !ImGui::GetCurrentContext()->WithinFrameScope) {
    return;
  }
  const int frame = ImGui::GetFrameCount();
  if (last_external_diff_frame_ == frame) {
    return;
  }
  last_external_diff_frame_ = frame;

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float w =
      std::min(gui::ScaledPx(680.0f), vp ? vp->WorkSize.x * 0.85f : 680.0f);
  const float h =
      std::min(gui::ScaledPx(420.0f), vp ? vp->WorkSize.y * 0.75f : 420.0f);
  ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
  if (ImGui::Begin("On-Disk vs Session ROM Diff###ExternalRomDiffWindow",
                   &show_external_rom_diff_,
                   ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::TextWrapped("File: %s", external_rom_diff_path_.c_str());
    const std::string short_sha =
        external_rom_diff_disk_sha256_.size() > 12
            ? external_rom_diff_disk_sha256_.substr(0, 12)
            : external_rom_diff_disk_sha256_;
    ImGui::TextDisabled(
        "Disk SHA: %s  |  Disk: %zu B  |  Session: %zu B  |  Changed: %zu B "
        "(%zu ranges)",
        short_sha.empty() ? "unknown" : short_sha.c_str(),
        external_rom_diff_disk_size_, external_rom_diff_memory_size_,
        external_rom_diff_total_bytes_, external_rom_diff_ranges_.size());
    gui::ThemedSeparator();
    if (!external_rom_diff_error_.empty()) {
      gui::ColoredText(external_rom_diff_error_.c_str(), gui::GetErrorColor());
    } else if (external_rom_diff_ranges_.empty()) {
      ImGui::TextWrapped(
          "No byte differences between the in-memory session ROM and disk.");
    } else {
      const auto* session = session_coordinator_
                                ? session_coordinator_->GetActiveRomSession()
                                : nullptr;
      static const std::vector<uint8_t> kEmptyRomBytes;
      const std::vector<uint8_t>& mem_bytes =
          session ? session->rom.vector() : kEmptyRomBytes;
      auto format_hex = [](const std::vector<uint8_t>& bytes, uint32_t start,
                           uint32_t end) {
        if (start >= bytes.size()) {
          return std::string("-");
        }
        const uint32_t clamped_end =
            std::min<uint32_t>(std::min<uint32_t>(end, start + 12),
                               static_cast<uint32_t>(bytes.size()));
        std::string out;
        for (uint32_t i = start; i < clamped_end; ++i) {
          if (!out.empty()) {
            out += ' ';
          }
          absl::StrAppendFormat(&out, "%02X", bytes[i]);
        }
        if (end > clamped_end) {
          out += " ...";
        }
        return out;
      };
      constexpr ImGuiTableFlags kTableFlags =
          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
          ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable;
      if (ImGui::BeginTable(
              "##ExternalRomDiffRanges", 4, kTableFlags,
              ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing() * 1.5f))) {
        ImGui::TableSetupColumn("PC Range", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(145.0f));
        ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed,
                                gui::ScaledPx(72.0f));
        ImGui::TableSetupColumn("On Disk", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("In Memory",
                                ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(external_rom_diff_ranges_.size()));
        while (clipper.Step()) {
          for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& [start, end] = external_rom_diff_ranges_[i];
            const uint32_t length = end >= start ? (end - start) : 0;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("0x%06X..0x%06X", start, end);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", length);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(
                format_hex(external_rom_diff_disk_bytes_, start, end).c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(format_hex(mem_bytes, start, end).c_str());
          }
        }
        ImGui::EndTable();
      }
    }
    if (ImGui::Button("Keep my edits##DiffKeep")) {
      QueueDeferredAction([this]() { KeepExternalRomEdits(); });
    }
    ImGui::SameLine();
    if (gui::ColoredButton("Discard and reload...##DiffReload",
                           gui::ButtonType::Warning)) {
      QueueDeferredAction([this]() { RequestDiscardExternalRomReload(); });
    }
    ImGui::SameLine();
    if (ImGui::Button("Close##DiffClose")) {
      show_external_rom_diff_ = false;
    }
  }
  ImGui::End();
}

void EditorManager::DrawDiscardAndReloadPopup() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float modal_w =
      std::min(gui::ScaledPx(500.0f), vp ? vp->WorkSize.x * 0.85f : 500.0f);
  ImGui::Dummy(ImVec2(modal_w, 0.0f));
  gui::ColoredText(ICON_MD_WARNING " Discard unsaved edits and reload ROM?",
                   gui::GetWarningColor());
  gui::ThemedSeparator();
  ImGui::Spacing();
  ImGui::TextWrapped(
      "You have unsaved in-memory edits, and a newer revision of the ROM is "
      "now on disk. Reloading will discard your unsaved edits and load the "
      "on-disk revision.");
  ImGui::Spacing();
  if (gui::ColoredButton("Discard and reload", gui::ButtonType::Warning)) {
    if (popup_manager_) {
      popup_manager_->Hide(kDiscardAndReloadExternalRomPopupId);
    }
    QueueDeferredAction([this]() {
      const absl::Status status = DiscardAndReloadExternalRomNow();
      if (!status.ok()) {
        toast_manager_.Show(std::string(status.message()), ToastType::kError);
      }
    });
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    if (popup_manager_) {
      popup_manager_->Hide(kDiscardAndReloadExternalRomPopupId);
    }
  }
}

void EditorManager::DrawExternalRomOverwriteConfirmPopup() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float modal_w =
      std::min(gui::ScaledPx(520.0f), vp ? vp->WorkSize.x * 0.85f : 520.0f);
  ImGui::Dummy(ImVec2(modal_w, 0.0f));
  gui::ColoredText(ICON_MD_WARNING
                   " Newer revision on disk will be overwritten",
                   gui::GetWarningColor());
  gui::ThemedSeparator();
  ImGui::Spacing();
  ImGui::TextWrapped(
      "You chose to keep your local edits over a newer revision on disk. "
      "Saving now will overwrite that on-disk revision with your current "
      "session edits.");
  ImGui::Spacing();
  if (gui::ColoredButton("Overwrite disk revision", gui::ButtonType::Warning)) {
    const auto target = pending_external_rom_save_target_;
    const auto save_as = pending_external_rom_save_as_filename_;
    pending_external_rom_save_as_filename_.reset();
    ConfirmOverwriteExternalRomSave();
    QueueDeferredAction([this, target, save_as]() {
      absl::Status status = absl::OkStatus();
      if (save_as.has_value()) {
        status = SaveRomAs(*save_as);
      } else {
        switch (target) {
          case ExternalRomOverwriteSaveTarget::kProject:
            status = SaveProject();
            break;
          case ExternalRomOverwriteSaveTarget::kSession:
            status = SaveCurrentSessionImpl(/*allow_dialogs=*/true);
            break;
          case ExternalRomOverwriteSaveTarget::kRom:
          case ExternalRomOverwriteSaveTarget::kNone:
            status = SaveRom();
            break;
        }
      }
      if (!status.ok() && !absl::IsCancelled(status)) {
        toast_manager_.Show(std::string(status.message()), ToastType::kError);
      }
    });
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Bring in..."))) {
    CancelOverwriteExternalRomSave();
    QueueDeferredAction([this]() {
      const absl::Status status = OpenSavedFileChanges();
      if (!status.ok()) {
        toast_manager_.Show(std::string(status.message()), ToastType::kError);
      }
    });
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    ImGui::SetTooltip("%s",
                      tr("Take the new rooms and keep your unsaved edits."));
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    CancelOverwriteExternalRomSave();
  }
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
  std::string revision_key = absl::StrFormat(
      "%lld:%llu", static_cast<long long>(mtime.time_since_epoch().count()),
      static_cast<unsigned long long>(size));
  if (session->rom_baseline && !session->rom_baseline->backing_sha256.empty()) {
    auto disk_sha = core::ComputeSourceArtifactFileSha256(rom_path);
    if (!disk_sha.ok()) {
      return;
    }
    changed = *disk_sha != session->rom_baseline->backing_sha256;
    revision_key = *disk_sha;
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
  if (!suppressed_external_rom_sha256_.empty() &&
      suppressed_external_rom_sha256_ == revision_key) {
    return;
  }
  suppressed_external_rom_sha256_.clear();
  external_rom_change_noticed_ = true;

  const bool dirty = SessionHasPendingRomWork(GetCurrentSessionIndex()) ||
                     session->editors.HasPendingProjectDraftChanges() ||
                     session->project_dirty || IsCurrentProjectDirty() ||
                     HasPendingRomSaveConfirmation();
  if (!dirty && auto_reload_clean_on_external_change_ &&
      !HasPendingUnsavedSessionAction()) {
    const absl::Status reload_status = ReloadExternalRomNow();
    if (reload_status.ok()) {
      toast_manager_.Show("Updated by agent", ToastType::kInfo);
      return;
    }
  }

  if (dirty) {
    external_rom_dirty_conflict_pending_ = true;
    status_bar_.SetNotification(
        "New agent revision on disk \u2014 see reload banner",
        StatusBarSegmentOptions{
            .on_click =
                [this, session_id = session->session_id()]() {
                  QueueDeferredAction([this, session_id]() {
                    if (GetCurrentSessionId() != session_id) {
                      return;
                    }
                    RequestDiscardExternalRomReload();
                  });
                },
            .tooltip = "Agent wrote an updated ROM while you have unsaved "
                       "edits. Use the reload banner to Keep My Edits, "
                       "Show Diff, or Discard and Reload."});
  } else {
    external_rom_dirty_conflict_pending_ = false;
    status_bar_.SetNotification(
        "ROM updated on disk \u2014 reload ready",
        StatusBarSegmentOptions{
            .on_click =
                [this, session_id = session->session_id()]() {
                  QueueDeferredAction([this, session_id]() {
                    if (GetCurrentSessionId() != session_id) {
                      return;
                    }
                    auto st = ReloadExternalRomNow();
                    if (!st.ok()) {
                      toast_manager_.Show(std::string(st.message()),
                                          ToastType::kError);
                    }
                  });
                },
            .tooltip = "Reload the updated ROM from disk into Yaze."});
  }
}

namespace {

bool IsChannelManagedBuildExecutable() {
  if (core::IsLocalUpdateChannelEnabledForCurrentProcess()) {
    return true;
  }
#ifdef YAZE_LOCAL_UPDATE_CHANNEL_ENABLED
  const auto channel_dir = core::ResolveActiveLocalUpdateChannelDir();
  const auto channel_root = core::ResolveLocalChannelRoot();
  const auto exe_or = util::PlatformPaths::GetExecutablePath();
  if (channel_dir.empty() || channel_root.empty() || !exe_or.ok()) {
    return false;
  }
  std::error_code ec;
  const auto norm_root =
      std::filesystem::weakly_canonical(channel_root, ec).lexically_normal();
  if (ec || norm_root.empty()) {
    return false;
  }
  const auto norm_exe =
      std::filesystem::weakly_canonical(*exe_or, ec).lexically_normal();
  if (ec || norm_exe.empty()) {
    return false;
  }
  auto root_it = norm_root.begin();
  auto exe_it = norm_exe.begin();
  for (; root_it != norm_root.end(); ++root_it, ++exe_it) {
    if (exe_it == norm_exe.end() || *root_it != *exe_it) {
      return false;
    }
  }
  return true;
#else
  return false;
#endif
}

}  // namespace

void EditorManager::PollLocalUpdateChannel() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  if (user_settings_.prefs().test_mode || !IsChannelManagedBuildExecutable()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_update_poll_time_ != std::chrono::steady_clock::time_point{} &&
      now - last_update_poll_time_ < std::chrono::seconds(10)) {
    return;
  }
  last_update_poll_time_ = now;

  const auto channel_dir = core::ResolveActiveLocalUpdateChannelDir();
  if (channel_dir.empty()) {
    return;
  }
  auto status_or = core::CheckLocalUpdateChannel(channel_dir);
  if (!status_or.ok()) {
    return;
  }
  cached_local_update_status_ = *status_or;
  if (!cached_local_update_status_.update_available) {
    if (local_update_ready_) {
      local_update_ready_ = false;
      if (!external_rom_change_noticed_) {
        status_bar_.ClearNotification();
      }
    }
    return;
  }
  if (!local_update_ready_) {
    local_update_ready_ = true;
    const std::string label = cached_local_update_status_.staged_label.empty()
                                  ? (cached_local_update_status_.channel.empty()
                                         ? std::string("latest")
                                         : cached_local_update_status_.channel)
                                  : cached_local_update_status_.staged_label;
    toast_manager_.Show(absl::StrFormat("Yaze update available (%s)", label),
                        ToastType::kInfo, 8.0f, "Update & Relaunch", [this]() {
                          QueueDeferredAction([this]() {
                            auto st = TriggerUpdateAndRelaunch();
                            if (!st.ok()) {
                              toast_manager_.Show(std::string(st.message()),
                                                  ToastType::kWarning);
                            }
                          });
                        });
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
  if (user_settings_.prefs().test_mode || !IsChannelManagedBuildExecutable()) {
    return false;
  }
  if (!core::ResolveActiveLocalUpdateChannelDir().empty()) {
    return true;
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
  const auto channel_dir = core::ResolveActiveLocalUpdateChannelDir();
  if (channel_dir.empty()) {
    return absl::FailedPreconditionError(
        "No active local update channel directory configured");
  }
  ASSIGN_OR_RETURN(const auto status,
                   core::CheckLocalUpdateChannel(channel_dir));
  cached_local_update_status_ = status;
  if (!status.update_available) {
    toast_manager_.Show("Yaze is already on the latest staged build",
                        ToastType::kInfo);
    return absl::OkStatus();
  }

  std::error_code ec;
  std::string resume_target;
  int dungeon_room_id = -1;
  if (current_project_.project_opened() &&
      IsCurrentProjectContextOwnedBySession(GetCurrentSessionId())) {
    const auto target =
        project::CanonicalProjectOpenTarget(current_project_.filepath);
    const auto abs_target = std::filesystem::absolute(target, ec);
    if (ec) {
      return absl::FailedPreconditionError(absl::StrCat(
          "Cannot resolve the project path for relaunch: ", ec.message()));
    }
    resume_target = abs_target.string();
    if (const auto* editor = GetCurrentEditor();
        editor && editor->type() == EditorType::kDungeon) {
      dungeon_room_id =
          static_cast<const DungeonEditorV2*>(editor)->current_room_id();
    }
  } else if (const auto* rom = GetCurrentRom();
             rom != nullptr && rom->is_loaded() && !rom->filename().empty()) {
    const auto abs_rom =
        std::filesystem::absolute(std::filesystem::path(rom->filename()), ec);
    resume_target =
        (ec || abs_rom.empty()) ? rom->filename() : abs_rom.string();
  }

  SessionRestoreState restore_state = CaptureSessionRestoreState();
  restore_state.relaunch_project_path = resume_target;
  if (dungeon_room_id >= 0) {
    restore_state.relaunch_room = dungeon_room_id;
  }
  if (const auto save_status = restore_state.Save(ResolveSessionRestorePath());
      !save_status.ok()) {
    LOG_WARN("EditorManager",
             "Failed to save session restore state before relaunch: %s",
             std::string(save_status.message()).c_str());
  }

  const bool use_updater_script =
      core::IsLocalUpdateChannelEnabledForCurrentProcess() &&
      !status.updater_script_path.empty() &&
      std::filesystem::is_regular_file(status.updater_script_path, ec) && !ec;
  if (!use_updater_script) {
    const absl::Status relaunch_status = core::RelaunchLocalUpdateChannelApp(
        status.app_path, resume_target, dungeon_room_id);
    if (!relaunch_status.ok()) {
      (void)SessionRestoreState::Delete(ResolveSessionRestorePath());
      return relaunch_status;
    }
    Quit();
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
  const std::string resume_room =
      dungeon_room_id >= 0 ? std::to_string(dungeon_room_id) : "";

  const pid_t child = fork();
  if (child < 0) {
    (void)SessionRestoreState::Delete(ResolveSessionRestorePath());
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
          "--relaunch", resume_target.empty() ? nullptr : "--project",
          resume_target.c_str(), resume_room.empty() ? nullptr : "--room",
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

}  // namespace yaze::editor
