#include <fstream>
#include "app/editor/editor_manager_internal.h"
#include "app/editor/system/session/oracle_run.h"
#include "app/editor/system/session/oracle_run_binding.h"

#include "app/editor/overworld/scratch_graphics_return.h"

namespace yaze::editor {

using namespace editor_manager_internal;

namespace {

std::string SurfaceDraftBuildWarning(const project::YazeProject& project) {
  const bool has_bg = !project.overlay_terrain.empty();
  const bool has_minish = !project.minish_terrain.empty();
  if (!has_bg && !has_minish) {
    return "";
  }
  const char* which = (has_bg && has_minish) ? "BG and Minish"
                      : has_bg               ? "BG"
                                             : "Minish";
  return absl::StrFormat(
      "Saved %s terrain drafts are excluded from ordinary Build. Compile a "
      "review copy with scripts/pencil/build_desktop_surfaces.command.",
      which);
}

struct TileJoin {
  struct Edit {
    int world;
    size_t x, y;
    uint16_t before, after;
  };
  std::vector<Edit> additions;
  std::string incoming, result;
  OverworldEditor* editor = nullptr;
  void Apply(bool forward) const {
    for (const auto& edit : additions)
      editor->overworld().GetMapTiles(edit.world)[edit.x][edit.y] =
          forward ? edit.after : edit.before;
  }
};

// Scoped to the noninteractive Save below. A join is valid only for this
// exact disk preimage AND the independently reconstructed complete result.
thread_local const TileJoin* joining = nullptr;

absl::StatusOr<TileJoin> PlanTileJoin(RomSession& session, Rom& incoming,
                                      const std::string& disk) {
  auto* editor = static_cast<OverworldEditor*>(
      session.editors.GetExistingEditor(EditorType::kOverworld));
  if (!editor || !editor->overworld().is_loaded() || !session.rom_baseline ||
      ComputeRomFileBytesSha256(session.rom) !=
          session.rom_baseline->backing_sha256 ||
      ComputeRomFileBytesSha256(incoming) != disk ||
      !core::FeatureFlags::get().overworld.kSaveOverworldMaps)
    return absl::FailedPreconditionError(
        "Cannot isolate the two sets of map edits.");
  TileJoin join;
  join.incoming = disk;
  join.editor = editor;
  auto baseline = std::make_unique<Rom>(session.rom);
  auto replay = std::make_unique<zelda3::Overworld>(baseline.get());
  auto updated = std::make_unique<zelda3::Overworld>(&incoming);
  const auto& options = editor->overworld().layout_inspect_options();
  RETURN_IF_ERROR(replay->Load(baseline.get(), options));
  RETURN_IF_ERROR(updated->Load(&incoming, options));
  bool local_tiles = false;
  for (int world = 0; world < 3; ++world) {
    auto& old = replay->GetMapTiles(world);
    auto& next = updated->GetMapTiles(world);
    const auto& local = editor->overworld().GetMapTiles(world);
    if (old.size() != next.size() || old.size() != local.size())
      return absl::AbortedError("Map dimensions changed.");
    for (size_t x = 0; x < old.size(); ++x) {
      if (old[x].size() != next[x].size() || old[x].size() != local[x].size())
        return absl::AbortedError("Map dimensions changed.");
      for (size_t y = 0; y < old[x].size(); ++y) {
        const auto base = old[x][y], mine = local[x][y], theirs = next[x][y];
        const auto choice = oracle_run::ResolveCell(base, mine, theirs);
        if (choice == oracle_run::Cell::kConflict)
          return absl::AbortedError(
              absl::StrFormat("Map $%02X tile (%d,%d) changed on both sides. "
                              "Original $%04X, yours $%04X, disk $%04X.",
                              world * 64 + (y / 32) * 8 + x / 32, x % 32,
                              y % 32, base, mine, theirs));
        if (choice == oracle_run::Cell::kIncoming)
          join.additions.push_back({world, x, y, mine, theirs});
        old[x][y] = theirs;
        if (mine != base) {
          local_tiles = true;
          next[x][y] = mine;
        }
      }
    }
  }
  if (!local_tiles)
    return absl::AbortedError("This draft needs a non-tile merge.");
  // Replay only the incoming cells against the original. Any change to
  // other tables, definitions, layouts or packing must stop the join.
  RETURN_IF_ERROR(replay->SaveNativeTerrain());
  if (ComputeRomFileBytesSha256(*baseline) != disk)
    return absl::AbortedError(
        "Incoming changes extend beyond reproducible map tiles.");
  // Native Tile32 packing preserves the slots of its starting image. A
  // second save on top of disk can allocate different slots than one Save
  // from the editor baseline. Reproduce the latter, then reload and verify
  // every decoded cell against the independent incoming-plus-local model.
  replay.reset();
  baseline = std::make_unique<Rom>(session.rom);
  replay = std::make_unique<zelda3::Overworld>(baseline.get());
  RETURN_IF_ERROR(replay->Load(baseline.get(), options));
  for (int world = 0; world < 3; ++world)
    replay->GetMapTiles(world) = updated->GetMapTiles(world);
  RETURN_IF_ERROR(replay->SaveNativeTerrain());
  join.result = ComputeRomFileBytesSha256(*baseline);
  replay = std::make_unique<zelda3::Overworld>(baseline.get());
  RETURN_IF_ERROR(replay->Load(baseline.get(), options));
  for (int world = 0; world < 3; ++world) {
    if (replay->GetMapTiles(world) != updated->GetMapTiles(world))
      return absl::AbortedError("Merged terrain failed native readback.");
  }
  return join;
}

// Keep the handoff local. The native document remains in the user's session.
// Repeated clicks on the same conflict should not create duplicate tickets.
absl::Status QueueRunConflict(const std::string& project,
                              const std::string& baseline,
                              const std::string& disk, std::string reason) {
#ifdef YAZE_WITH_JSON
  namespace fs = std::filesystem;
  const auto queue =
      fs::path(project).parent_path() / ".workspace/yaze/run-conflicts";
  const auto id =
      core::ComputeSourceArtifactSha256(project + baseline + disk + reason);
  const auto dest = queue / (id + ".json");
  std::error_code ec;
  fs::create_directories(queue, ec);
  if (!ec && !fs::exists(dest, ec) && !ec) {
    const auto temp = queue / (id + ".tmp");
    std::ofstream out(temp);
    out << nlohmann::json{{"kind", "yaze.run_conflict.v1"},
                          {"project", project},
                          {"baseline_sha256", baseline},
                          {"disk_sha256", disk},
                          {"reason", reason},
                          {"action",
                           "Preserve open drafts. Compare saved and incoming "
                           "work before native reconciliation."}}
               .dump(2);
    out.close();
    if (out)
      fs::rename(temp, dest, ec);
    else
      ec = std::make_error_code(std::errc::io_error);
  }
  if (!ec)
    return absl::AbortedError(
        "Run paused. Queued for agent review. Keep this session open. " +
        reason);
#endif
  return absl::AbortedError(
      "Run paused. Could not queue review. Keep this session open. " + reason);
}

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

}  // namespace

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
        "Save a Yaze project before creating or opening Special World terrain");
  }
  if (!IsCurrentProjectContextOwnedBySession(GetCurrentSessionId())) {
    return absl::FailedPreconditionError(
        "Special World terrain requires its project session to be active");
  }
  auto* rom = GetCurrentRom();
  if (!rom || !rom->is_loaded() || !GetCurrentEditorSet()) {
    return absl::FailedPreconditionError(
        "Load the project's ROM before creating or opening Special World "
        "terrain");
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
  options.filters.push_back({"Special World terrain source", "json"});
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

void EditorManager::RecordGuiRomAdoptionLedger(
    const std::string& project_filepath, const std::string& rom_path_input,
    const std::string& old_expected_hash, const std::string& new_expected_hash,
    const std::string& old_manifest_sha1, const std::string& new_manifest_sha1,
    const std::string& new_crc32, absl::string_view reason) {
  namespace fs = std::filesystem;
  if (project_filepath.empty()) {
    return;
  }
  const fs::path ledger_path = project::RomAdoptionLedgerPath(project_filepath);
  if (ledger_path.empty()) {
    return;
  }
  std::error_code ec;
  fs::path abs_project = fs::absolute(fs::path(project_filepath), ec);
  if (ec) {
    abs_project = fs::path(project_filepath);
    ec.clear();
  }
  abs_project = abs_project.lexically_normal();

  fs::path rom_abs;
  if (!rom_path_input.empty()) {
    rom_abs = fs::absolute(fs::path(rom_path_input), ec);
    if (ec) {
      rom_abs = fs::path(rom_path_input);
      ec.clear();
    }
    rom_abs = rom_abs.lexically_normal();
  }

  const auto history = project::ReadRomAdoptionLedgerHistory(ledger_path);
  std::string new_sha256;
  if (!rom_abs.empty()) {
    if (auto sha256_or = core::ComputeSourceArtifactFileSha256(rom_abs);
        sha256_or.ok()) {
      new_sha256 = *sha256_or;
    } else {
      LOG_WARN("EditorManager",
               "ROM adoption ledger SHA-256 computation skipped for %s: %s",
               rom_abs.string().c_str(),
               std::string(sha256_or.status().message()).c_str());
    }
  }

  project::RomAdoptionLedgerRecord record;
  record.project = abs_project.string();
  record.rom = rom_abs.string();
  record.old_expected_hash =
      std::string(absl::StripAsciiWhitespace(old_expected_hash));
  record.new_expected_hash =
      std::string(absl::StripAsciiWhitespace(new_expected_hash));
  record.old_manifest_sha1 = old_manifest_sha1;
  record.new_manifest_sha1 = new_manifest_sha1;
  if (history.has_entries && !history.last_sha256.empty()) {
    record.old_sha256 = history.last_sha256;
    record.old_sha256_source = "ledger";
  } else {
    record.old_sha256_source = "none";
  }
  record.new_sha256 = new_sha256;
  record.new_crc32 = new_crc32;
  record.reason = std::string(reason);
  if (auto status = project::AppendRomAdoptionLedgerRecord(ledger_path, record);
      !status.ok()) {
    LOG_WARN("EditorManager", "ROM adoption ledger not updated (%s): %s",
             ledger_path.string().c_str(),
             std::string(status.message()).c_str());
  }
}

absl::Status EditorManager::RecordProjectRomHash(const std::string& adopted,
                                                 absl::string_view reason) {
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError("No project is open");
  }
  // Write only expected_hash in the project descriptor (and manifest romChecksum
  // on .yazeproj bundles), preserving comments and external formatting.
  const std::string previous = current_project_.rom_metadata.expected_hash;
  const std::filesystem::path bundle =
      std::filesystem::path(current_project_.filepath).parent_path();
  const bool has_bundle_manifest =
      bundle.extension() == ".yazeproj" &&
      std::filesystem::exists(bundle / "manifest.json");
  const std::string old_manifest_sha1 =
      has_bundle_manifest ? project::ReadBundleManifestRomSha1(bundle) : "";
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
  std::string new_manifest_sha1 = old_manifest_sha1;
  if (sha1.size() == 40 && has_bundle_manifest) {
    if (auto manifest_status =
            project::UpdateBundleManifestRomChecksum(bundle, sha1);
        !manifest_status.ok()) {
      LOG_WARN("EditorManager", "manifest romChecksum not updated: %s",
               std::string(manifest_status.message()).c_str());
    } else {
      new_manifest_sha1 = sha1;
    }
  }
  const bool hash_changed = absl::StripAsciiWhitespace(previous) !=
                            absl::StripAsciiWhitespace(adopted);
  const bool manifest_changed = old_manifest_sha1 != new_manifest_sha1;
  if (hash_changed || manifest_changed) {
    std::string rom_path;
    if (auto* rom = GetCurrentRom();
        rom != nullptr && !rom->filename().empty()) {
      rom_path = rom->filename();
    } else if (!current_project_.rom_filename.empty()) {
      rom_path =
          current_project_.GetAbsolutePath(current_project_.rom_filename);
    }
    RecordGuiRomAdoptionLedger(current_project_.filepath, rom_path, previous,
                               adopted, old_manifest_sha1, new_manifest_sha1,
                               rom_lifecycle_.current_rom_hash(), reason);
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

absl::Status EditorManager::CheckOrPromptProjectSaveLease(
    bool allow_dialogs, std::function<absl::Status()> retry_action) {
  if (!current_project_.project_opened()) {
    return absl::OkStatus();
  }
  const std::string lock_path = ResolveProjectEditorLockPath(current_project_);
  if (lock_path.empty()) {
    return absl::OkStatus();
  }
  auto it = project_editor_locks_.find(lock_path);
  if (it == project_editor_locks_.end() || !it->second) {
    return absl::OkStatus();
  }
  // A user-confirmed "Save Anyway" (single-use) also covers the project save
  // that a GfxSheetSource-selected ROM save dispatches to.
  const absl::Status lease_status =
      it->second->CheckSaveAllowed(rom_lifecycle_.ShouldBypassLockLease());
  if (lease_status.ok()) {
    return absl::OkStatus();
  }
  if (!allow_dialogs) {
    return lease_status;
  }
  const auto active_lease = it->second->ActiveLease();
  const std::string lease_desc =
      active_lease.has_value() ? core::DescribeEditorLockLease(*active_lease)
                               : std::string(lease_status.message());
  rom_lifecycle_.SetLockLeaseConfirmPending(lease_desc);
  toast_manager_.Show(
      absl::StrFormat("ROM locked by external lease (%s).", lease_desc),
      ToastType::kWarning, 15.0f, "Save Anyway",
      [this, retry = std::move(retry_action)]() {
        rom_lifecycle_.ConfirmLockLeaseBypass();
        const absl::Status resume_status = retry ? retry() : absl::OkStatus();
        if (!resume_status.ok() && !rom_lifecycle_.HasPendingRomSave()) {
          // No request owns the bypass: it must not outlive this attempt.
          rom_lifecycle_.ConsumeLockLeaseBypass();
        }
        if (!resume_status.ok() && !absl::IsCancelled(resume_status)) {
          toast_manager_.Show(
              absl::StrFormat("Save failed: %s", resume_status.message()),
              ToastType::kError);
        }
      });
  return absl::CancelledError(
      absl::StrFormat("Lock lease confirmation required (%s)", lease_desc));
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

absl::Status EditorManager::SaveProject(
    bool allow_dialogs, std::function<absl::Status()> retry_action) {
  ++external_rom_save_depth_;
  const bool lease_bypass_armed = rom_lifecycle_.ShouldBypassLockLease();
  absl::Status status = SaveProjectImpl(allow_dialogs, std::move(retry_action));
  --external_rom_save_depth_;
  status = SettleSavedFile(status);
  if (status.ok() && lease_bypass_armed) {
    // The lock-lease bypass is single-use, as in SaveRomInternal.
    rom_lifecycle_.ConsumeLockLeaseBypass();
  }
  if (status.ok() && external_rom_save_depth_ == 0) {
    ConsumeExternalRomOverwriteApproval();
  }
  return status;
}

absl::Status EditorManager::SaveProjectImpl(
    bool allow_dialogs, std::function<absl::Status()> retry_action) {
  if (!retry_action) {
    retry_action = [this]() {
      return rom_lifecycle_.HasPendingRomSave()
                 ? ResumePendingRomSave()
                 : SaveProject(/*allow_dialogs=*/true);
    };
  }
  RETURN_IF_ERROR(
      CheckOrPromptProjectSaveLease(allow_dialogs, std::move(retry_action)));
  if (allow_dialogs)
    RETURN_IF_ERROR(MoveOntoSavedFile(
        [this]() { return SaveProject(/*allow_dialogs=*/true); }));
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
    return SaveRomImpl(allow_dialogs, ExternalRomOverwriteSaveTarget::kProject);
  }
  std::optional<core::GfxSheetSource> source_without_editor;
  core::GfxSheetSource* graphics_source = nullptr;
  GraphicsEditor* source_editor = nullptr;
  std::optional<core::GfxSheetSource::Plan> source_plan;
  OverworldEditor* terrain_editor = nullptr;
  DungeonEditorV2* frame_editor = nullptr;
  std::vector<core::SourceArtifactUpdate> frame_updates;
  std::unique_ptr<PreparedRomSave> prepared_rom;
  if (source_selected) {
    if (!save_session)
      return absl::FailedPreconditionError(
          "Source save needs its owning session");
    auto& editors = save_session->editors;
    auto* dungeon = static_cast<DungeonEditorV2*>(
        editors.GetExistingEditor(EditorType::kDungeon));
    frame_editor = dungeon;
    if (dungeon) {
      ASSIGN_OR_RETURN(frame_updates, dungeon->PrepareFrameChanges());
    }
    terrain_editor = static_cast<OverworldEditor*>(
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
        (dungeon && dungeon->HasIndependentProjectDraftChanges()) ||
        (terrain_editor &&
         terrain_editor->HasIndependentProjectDraftChanges()) ||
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
  bool room_swaps_saved = false;
  if (source_plan) {
    auto candidate = current_project_;
    if (terrain_editor)
      RETURN_IF_ERROR(terrain_editor->PrepareMinishProjectSave(&candidate));
    ApplyProjectSaveSettings(&candidate, /*include_recent_files=*/true);
    candidate.graphics_sheets.source_spec_sha1 = source_plan->sha1;
    auto updates = source_plan->updates;
    updates.insert(updates.end(), frame_updates.begin(), frame_updates.end());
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
    const auto disk_hash = core::ComputeSourceArtifactSha256(disk_rom);
    const bool joined =
        joining && prepared_rom && !allow_dialogs &&
        joining->incoming == disk_hash &&
        joining->result == ComputeRomFileBytesSha256(*prepared_rom->rom);
    if (joining && !joined)
      return absl::AbortedError(
          "Native save does not reproduce the verified tile merge.");
    if (prepared_rom != nullptr && !joined) {
      RETURN_IF_ERROR(CheckExternalRomOverwriteAtDestination(
          rom_path, allow_dialogs,
          rom_lifecycle_.HasPendingRomSave()
              ? ExternalRomOverwriteSaveTarget::kRom
              : ExternalRomOverwriteSaveTarget::kProject));
    }
    if (!save_session->rom_baseline ||
        (!joined && disk_hash != save_session->rom_baseline->backing_sha256 &&
         !(prepared_rom != nullptr &&
           IsExternalRomOverwriteApprovedForDisk(rom_path))))
      return absl::FailedPreconditionError(
          "ROM backing file differs from the loaded source project; draft "
          "retained");
    std::string saved_rom_sha1;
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
      saved_rom_sha1 = identity.sha1;
      candidate.rom_metadata.expected_hash =
          candidate.rom_metadata.adopt_hash_on_open && !identity.sha1.empty()
              ? identity.sha1
              : identity.crc32;
      for (auto& update : artifacts.updates)
        updates.push_back(std::move(update));
      save_warnings = std::move(artifacts.warnings);
      // Names and dungeons follow swapped rooms in the same transaction. The
      // rooms still save if the list can't change; the swap stays queued.
      if (frame_editor && frame_editor->HasPendingRoomSwapOwnership()) {
        auto swapped = frame_editor->PlanRoomSwapOwnership(&candidate);
        if (!swapped.ok()) {
          save_warnings.push_back(absl::StrFormat(
              "Rooms saved, but their names and dungeons didn't move: %s",
              swapped.status().message()));
        } else {
          room_swaps_saved = true;
          if (*swapped)
            updates.push_back(std::move(**swapped));
        }
      }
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
      if (frame_editor)
        frame_editor->AcceptFrameChanges(frame_updates);
      if (prepared_rom) {
        prepared_rom->rom->set_dirty(false);
        prepared_rom->Commit();
        CaptureCurrentRomIdentity(/*preserve_editing_source=*/true);
        save_session->backup_restore_pending = false;
        rom_lifecycle_.CancelRomWriteConfirm();
      }
      current_project_ = std::move(candidate);
      if (saved_rom_sha1.size() == 40) {
        const std::filesystem::path bundle =
            std::filesystem::path(current_project_.filepath).parent_path();
        if (bundle.extension() == ".yazeproj" &&
            std::filesystem::exists(bundle / "manifest.json")) {
          if (auto manifest_status = project::UpdateBundleManifestRomChecksum(
                  bundle, saved_rom_sha1);
              !manifest_status.ok()) {
            LOG_WARN("EditorManager", "manifest romChecksum not updated: %s",
                     std::string(manifest_status.message()).c_str());
          }
        }
      }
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
    if (room_swaps_saved)
      frame_editor->AcceptRoomSwapOwnership();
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
                       "Project Special World terrain is unavailable");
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
  if (oracle_run::Enabled(current_project_)) {
    auto* session = session_coordinator_
                        ? session_coordinator_->GetActiveRomSession()
                        : nullptr;
    if (!session || !session->rom_baseline || !active_rom ||
        !active_rom->is_loaded())
      return absl::FailedPreconditionError("Open the saved project ROM first");
    ASSIGN_OR_RETURN(const auto disk, core::ComputeSourceArtifactFileSha256(
                                          active_rom->filename()));
    if (session->rom_baseline->backing_sha256 != disk)
      return absl::FailedPreconditionError(
          "The saved ROM changed outside this session");
    RETURN_IF_ERROR(current_project_.CheckDescriptorUnchangedOnDisk());
  }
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
  if (auto* beta = PublishedBetaPanel::ForLauncher())
    beta->Refresh();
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
  const std::string draft_warning = SurfaceDraftBuildWarning(current_project_);
  const std::string detail =
      draft_warning.empty()
          ? summary
          : (summary.empty()
                 ? draft_warning
                 : absl::StrFormat("%s\n%s", summary, draft_warning));
  UpdateBuildWorkflowStatus(&status_bar_, project_management_panel_.get(),
                            MakeBuildStatus("Build succeeded", detail,
                                            ProjectWorkflowState::kSuccess));
  toast_manager_.Show(
      summary.empty() ? "Project build completed"
                      : absl::StrFormat("Project build completed: %s", summary),
      ToastType::kSuccess);
  if (!draft_warning.empty()) {
    toast_manager_.Show(draft_warning, ToastType::kWarning, 10.0f);
    LOG_WARN("EditorManager", "%s", draft_warning.c_str());
  }
  LOG_INFO("EditorManager", "Project build completed: %s", summary.c_str());
  return absl::OkStatus();
}

void EditorManager::QueueBuildCurrentProject() {
  if (auto* beta = PublishedBetaPanel::ForLauncher())
    beta->Refresh();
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

  const std::string draft_warning = SurfaceDraftBuildWarning(current_project_);
  UpdateBuildWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeBuildStatus("Build running",
                      draft_warning.empty()
                          ? "Running the configured project build command"
                          : draft_warning,
                      ProjectWorkflowState::kRunning, "", true));
  if (!draft_warning.empty()) {
    toast_manager_.Show(draft_warning, ToastType::kWarning, 10.0f);
    LOG_WARN("EditorManager", "%s", draft_warning.c_str());
  }
  if (project_management_panel_) {
    project_management_panel_->SetBuildLogOutput("");
  }
  ContentRegistry::Context::SetBuildWorkflowLog("");
}

void EditorManager::CancelQueuedProjectBuild() {
  if (oracle_run::pending.owner == this)
    oracle_run::pending = {};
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
  const bool automatic =
      !oracle_run::strict && oracle_run::Enabled(current_project_);
  const auto session_id = GetCurrentSessionId();
  const std::string project_path = current_project_.filepath;
  auto wait_for_build = [&]() -> absl::Status {
    const auto active =
        project_manager_.GetBuildStatusForOwner(session_id, project_path);
    if (!active ||
        active->terminal_state != ProjectBuildTerminalState::kRunning ||
        !active->attempt_id)
      return absl::FailedPreconditionError(
          "Build did not start. Check Build output.");
    oracle_run::pending = {this, session_id, project_path, active->attempt_id};
    UpdateRunWorkflowStatus(
        &status_bar_, project_management_panel_.get(),
        MakeRunStatus(
            "Run after build",
            "Run will recheck your saved edits when the build finishes.",
            ProjectWorkflowState::kRunning));
    return absl::OkStatus();
  };
  auto prepare = [&]() -> absl::Status {
    if (HasPendingUnsavedSessionAction() || HasPendingRomSaveConfirmation() ||
        pending_external_rom_overwrite_confirm_ ||
        rom_lifecycle_.HasPendingRomSave())
      return absl::FailedPreconditionError(
          "Finish the pending editor action before Run");
    auto* session = session_coordinator_
                        ? session_coordinator_->GetActiveRomSession()
                        : nullptr;
    if (!session || !session->rom_baseline || !session->rom.is_loaded() ||
        !IsCurrentProjectContextOwnedBySession(session_id) ||
        !SessionCoordinator::PathsReferToSameBackingFile(
            session->rom.filename(),
            current_project_.GetAbsolutePath(current_project_.rom_filename)))
      return absl::FailedPreconditionError(
          "Run needs the original project ROM session");
    const std::string base = session->rom_baseline->backing_sha256;
    ASSIGN_OR_RETURN(const auto disk, core::ComputeSourceArtifactFileSha256(
                                          session->rom.filename()));
    CaptureActiveProjectEditingState();
    const bool dirty = SessionHasPendingUnsavedWork(GetCurrentSessionIndex()) ||
                       HasUnsavedWorkForExternalReload();
    if (base.empty() || session->backup_restore_pending ||
        allow_external_rom_overwrite_once_ ||
        allow_external_descriptor_overwrite_once_)
      return absl::FailedPreconditionError(
          "Resolve the pending restore or overwrite before Run");
    std::optional<TileJoin> join;
    if (base != disk && dirty) {
      if (!core::GfxSheetSource::Selected(current_project_) ||
          session->project_dirty || session->native_save_completion_pending ||
          session->editors.HasPendingProjectDraftChanges())
        return QueueRunConflict(project_path, base, disk,
                                "The project and your draft both changed.");
      Rom incoming;
      RETURN_IF_ERROR(
          rom_file_manager_.LoadRom(&incoming, session->rom.filename()));
      AdmitProjectSessionPageTile16(*session, &incoming);
      auto planned = PlanTileJoin(*session, incoming, disk);
      if (!planned.ok())
        return QueueRunConflict(project_path, base, disk,
                                std::string(planned.status().message()));
      join.emplace(std::move(*planned));
    }
    if (!current_project_.CheckDescriptorUnchangedOnDisk().ok()) {
      // A reconciled agent save also changes the ROM pin. Admit only that
      // exact line, never silently take new commands, paths or editor settings.
      auto pin_only = [&]() -> bool {
        if (base == disk || !current_project_.loaded_descriptor_bytes())
          return false;
        Rom latest;
        if (!rom_file_manager_.LoadRom(&latest, session->rom.filename()).ok() ||
            ComputeRomFileBytesSha256(latest) != disk)
          return false;
        const auto identity =
            util::ComputeRomIdentityHashes(latest.data(), latest.size());
        std::string expected = *current_project_.loaded_descriptor_bytes();
        const std::string old =
            "\nexpected_hash=" + current_project_.rom_metadata.expected_hash +
            "\n";
        const auto pos = expected.find(old);
        if (pos == std::string::npos || identity.sha1.empty())
          return false;
        expected.replace(pos, old.size(),
                         "\nexpected_hash=" + identity.sha1 + "\n");
        std::ifstream input(project_path, std::ios::binary);
        if (!input ||
            std::string(std::istreambuf_iterator<char>(input), {}) != expected)
          return false;
        if (!current_project_.RefreshDescriptorBaselineFromDisk().ok() ||
            current_project_.loaded_descriptor_bytes() != expected)
          return false;
        if (session->game_data.gfx_sheet_source)
          session->game_data.gfx_sheet_source->RebaseDescriptorBaseline(
              expected);
        return true;
      };
      if (!pin_only())
        return QueueRunConflict(project_path, base, disk,
                                "Project settings changed on disk.");
    }
    if (join) {
      join->Apply(true);
      joining = &*join;
      const absl::Cleanup reset_join = [] {
        joining = nullptr;
      };
      const auto saved = SaveCurrentSession(/*allow_dialogs=*/false);
      if (!saved.ok()) {
        if (session->rom_baseline &&
            session->rom_baseline->backing_sha256 == base)
          join->Apply(false);
        return QueueRunConflict(project_path, base, disk,
                                std::string(saved.message()));
      }
      join->editor->RefreshPaletteVisuals();
    } else if (base != disk) {
      RETURN_IF_ERROR(ReloadExternalRomNow());
    } else if (dirty || session->native_save_completion_pending) {
      const auto saved = SaveCurrentSession(/*allow_dialogs=*/false);
      if (!saved.ok())
        return QueueRunConflict(project_path, base, disk,
                                std::string(saved.message()));
    }
    if (GetCurrentSessionId() != session_id ||
        current_project_.filepath != project_path)
      return absl::AbortedError("Project changed during Run");
    return ValidateProjectBuildEditorReadiness();
  };
  if (automatic) {
    if (project_manager_.HasActiveProjectBuild()) {
      RETURN_IF_ERROR(ValidateProjectBuildEditorReadiness());
      return wait_for_build();
    }
    const auto status = prepare();
    if (!status.ok()) {
      UpdateRunWorkflowStatus(
          &status_bar_, project_management_panel_.get(),
          MakeRunStatus("Run paused", std::string(status.message()),
                        ProjectWorkflowState::kFailure));
      toast_manager_.Show(std::string(status.message()), ToastType::kWarning,
                          8.0f);
      return status;
    }
  }
  if (auto* beta = PublishedBetaPanel::ForLauncher())
    beta->Refresh();
  UpdateRunWorkflowStatus(
      &status_bar_, project_management_panel_.get(),
      MakeRunStatus("Run queued",
                    "Preparing the project output for emulator reload",
                    ProjectWorkflowState::kRunning));

  auto selection_or = project_manager_.ValidateProjectRunSelection(
      MakeProjectRunPrepareInputs());
  if (automatic && !selection_or.ok()) {
    // Re-establish the native generation after an external save only through
    // the normal coordinated Save, which checks the lease and disk preimages.
    const auto inputs = MakeProjectRunPrepareInputs();
    if (!inputs.native_save_completion_pending &&
        core::GfxSheetSource::Selected(current_project_) &&
        !rom_lifecycle_
             .CaptureSavedBuildInputIdentity(
                 current_project_, NativeSaveEditingSourcePath(), false)
             .ok()) {
      const auto saved = SaveProject(/*allow_dialogs=*/false);
      if (!saved.ok()) {
        toast_manager_.Show(std::string(saved.message()), ToastType::kWarning,
                            8.0f);
        return saved;
      }
      RETURN_IF_ERROR(ValidateProjectBuildEditorReadiness());
    }
    // Use the standard asynchronous build, including its saved-generation
    // binding, wall-profile check, cancellation and terminal validation.
    QueueBuildCurrentProject();
    return wait_for_build();
  }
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

  // The source scan and cartridge read can overlap a new agent save.
  if (oracle_run::Enabled(current_project_))
    RETURN_IF_ERROR(ValidateProjectBuildEditorReadiness());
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
            "%s is experimental. Save a copy before testing changes.",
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

  // Capture Scratch before asset loading can open the Graphics defaults.
  const auto session = GetCurrentSessionId();
  auto* editors = GetCurrentEditorSet();
  const auto source = window_manager_.GetActiveCategory();
  auto visit = scratch_visit_;
  if (editor_type == EditorType::kGraphics && source == "Overworld" &&
      editors && ImGui::GetCurrentContext() &&
      window_manager_.IsWindowOpen(session, "overworld.scratch")) {
    const auto name =
        window_manager_.GetWorkspaceWindowName(session, "overworld.scratch");
    auto* window =
        name.empty() ? nullptr : ImGui::FindWindowByName(name.c_str());
    if (window && window->WasActive && !window->Hidden &&
        (!window->DockNode || window->DockNode->VisibleWindow == window)) {
      visit = std::make_shared<ScratchGraphicsReturn>(
          window_manager_, session, editors->HasPendingGraphicsChanges());
    } else {
      visit.reset();
    }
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

  if (visit && editors && session == GetCurrentSessionId() &&
      editors == GetCurrentEditorSet() && status.ok()) {
    if (editor_type == EditorType::kGraphics && source == "Overworld") {
      scratch_visit_ = visit;
      QueueDeferredAction([this, visit] {
        if (scratch_visit_ == visit)
          visit->AfterLayout(window_manager_);
      });
    } else if (source == "Graphics" && editor_type == EditorType::kOverworld) {
      visit->Release(window_manager_, editors->HasPendingGraphicsChanges());
      QueueDeferredAction([this, visit] {
        if (scratch_visit_ == visit) {
          visit->FocusScratch(window_manager_);
          scratch_visit_.reset();
        }
      });
    } else if (editor_type != EditorType::kGraphics) {
      scratch_visit_.reset();
    }
  } else {
    scratch_visit_.reset();
  }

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
  deps.before_source_publish = [this]() -> absl::Status {
    if (current_project_.project_opened())
      RETURN_IF_ERROR(
          core::CheckNativeSaveReceiptOwner(current_project_.filepath));
    return RetireNativeSaveTransfer("rebound");
  };
  deps.show_history = [this](EditorType type, int id) {
    QueueDeferredAction([this, type, id]() {
      if (auto status = OpenItemHistory(type, id); !status.ok())
        toast_manager_.Show(std::string(status.message()), ToastType::kError);
    });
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
