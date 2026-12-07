#include "app/editor/system/session/rom_lifecycle_manager.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "core/hack_manifest.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
#include <nlohmann/json.hpp>
#endif
#include "util/rom_hash.h"
#include "zelda3/dungeon/oracle_rom_safety_preflight.h"

namespace yaze::editor {

namespace {

std::string NormalizePath(std::string value) {
  if (value.empty()) {
    return value;
  }
  std::filesystem::path path(value);
  path = path.lexically_normal();
  path.make_preferred();
  return path.string();
}

std::string Lowercase(std::string value) {
  absl::AsciiStrToLower(&value);
  return value;
}

bool PathsMatch(const std::string& lhs, const std::string& rhs) {
  if (lhs.empty() || rhs.empty()) {
    return false;
  }
  const std::string normalized_lhs = NormalizePath(lhs);
  const std::string normalized_rhs = NormalizePath(rhs);
  if (normalized_lhs == normalized_rhs) {
    return true;
  }
  std::error_code ec;
  if (std::filesystem::equivalent(normalized_lhs, normalized_rhs, ec) && !ec) {
    return true;
  }
  // Only match by basename alone when at least one side has no parent directory
  // (e.g. a legacy bare filename in project.rom_filename). Two distinct
  // directory paths such as Draft.yazeproj/rom and Source.yazeproj/rom are
  // never the same file.
  const std::filesystem::path lhs_path(normalized_lhs);
  const std::filesystem::path rhs_path(normalized_rhs);
  if (!lhs_path.has_parent_path() || !rhs_path.has_parent_path()) {
    return Lowercase(lhs_path.filename().string()) ==
           Lowercase(rhs_path.filename().string());
  }
  return false;
}

struct RomTargetInfo {
  std::string loaded_path;
  std::string configured_project_path;
  std::string editable_target_path;
  std::string build_output_path;
  bool matches_configured_project = false;
  bool matches_editable_target = false;
  bool matches_build_output = false;
};

std::string GetEditableProjectRomPath(const project::YazeProject* project) {
  if (!project) {
    return "";
  }
  if (project->hack_manifest.loaded() &&
      !project->hack_manifest.build_pipeline().dev_rom.empty()) {
    const std::string development_rom = NormalizePath(project->GetAbsolutePath(
        project->hack_manifest.build_pipeline().dev_rom));
    std::error_code ec;
    const auto canonical_rom = std::filesystem::canonical(development_rom, ec);
    return ec ? development_rom : NormalizePath(canonical_rom.string());
  }
  return NormalizePath(project->GetAbsolutePath(project->rom_filename));
}

std::string GetBuildOutputProjectRomPath(
    const project::YazeProject* project,
    const std::string& editable_target_path) {
  if (!project) {
    return "";
  }
  if (project->hack_manifest.loaded() &&
      !project->hack_manifest.build_pipeline().patched_rom.empty()) {
    const std::string manifest_patched = NormalizePath(project->GetAbsolutePath(
        project->hack_manifest.build_pipeline().patched_rom));
    // Ignore self-contradictory manifests where patched_rom names dev_rom.
    if (editable_target_path.empty() ||
        !PathsMatch(editable_target_path, manifest_patched)) {
      return manifest_patched;
    }
  }
  if (project->build_target.empty()) {
    return "";
  }
  const std::string fallback_target =
      NormalizePath(project->GetAbsolutePath(project->build_target));
  if (!editable_target_path.empty() &&
      PathsMatch(editable_target_path, fallback_target)) {
    return "";
  }
  return fallback_target;
}

RomTargetInfo GetRomTargetInfo(const project::YazeProject* project,
                               const std::string& loaded_path) {
  RomTargetInfo info;
  info.loaded_path = NormalizePath(loaded_path);
  if (!project) {
    return info;
  }

  info.configured_project_path = NormalizePath(project->rom_filename);
  info.matches_configured_project =
      PathsMatch(info.loaded_path, info.configured_project_path);

  info.editable_target_path = GetEditableProjectRomPath(project);
  info.build_output_path =
      GetBuildOutputProjectRomPath(project, info.editable_target_path);
  info.matches_editable_target =
      PathsMatch(info.loaded_path, info.editable_target_path);
  info.matches_build_output =
      !info.build_output_path.empty() &&
      (info.editable_target_path.empty() ||
       !PathsMatch(info.editable_target_path, info.build_output_path)) &&
      PathsMatch(info.loaded_path, info.build_output_path);
  return info;
}

std::string GetEditableTargetPath(const RomTargetInfo& info) {
  if (!info.editable_target_path.empty()) {
    return info.editable_target_path;
  }
  if (!info.configured_project_path.empty()) {
    return info.configured_project_path;
  }
  return "(unknown)";
}

}  // namespace

RomLifecycleManager::RomLifecycleManager(Dependencies deps)
    : rom_file_manager_(deps.rom_file_manager),
      session_coordinator_(deps.session_coordinator),
      toast_manager_(deps.toast_manager),
      popup_manager_(deps.popup_manager),
      project_(deps.project) {}

void RomLifecycleManager::Initialize(Dependencies deps) {
  rom_file_manager_ = deps.rom_file_manager;
  session_coordinator_ = deps.session_coordinator;
  toast_manager_ = deps.toast_manager;
  popup_manager_ = deps.popup_manager;
  project_ = deps.project;
}

// =============================================================================
// ROM Hash & Write Policy
// =============================================================================

void RomLifecycleManager::ActivateRomIdentity(const RomSession* session) {
  if (!session || !session->rom.is_loaded() || !session->rom_baseline) {
    current_rom_identity_ = {};
    current_rom_path_.clear();
    current_rom_editing_source_path_.clear();
    return;
  }
  current_rom_identity_ = session->rom_baseline->hashes;
  current_rom_path_ = session->rom_baseline->normalized_path;
  current_rom_editing_source_path_ = session->rom_baseline->editing_source_path;
}

bool RomLifecycleManager::HasEditableSource(
    const std::string& source_path) const {
  // Save As must retain the editing-target exemption only for this session's
  // own descendants. A hash-matched foreign ROM does not acquire it by saving.
  if (current_rom_path_.empty() ||
      NormalizePath(source_path) != current_rom_path_) {
    return false;
  }
  const auto source =
      GetRomTargetInfo(project_, current_rom_editing_source_path_);
  return source.matches_editable_target && !source.matches_build_output;
}

bool RomLifecycleManager::IsRomHashMismatch() const {
  if (!project_ || !project_->project_opened()) {
    return false;
  }
  const auto target_info = GetRomTargetInfo(project_, current_rom_path_);
  if ((target_info.matches_editable_target ||
       HasEditableSource(current_rom_path_)) &&
      !target_info.matches_build_output) {
    return false;
  }
  return IsRomIdentityMismatch();
}

bool RomLifecycleManager::IsRomIdentityMismatch() const {
  if (!project_ || !project_->project_opened()) {
    return false;
  }
  const std::string expected(
      absl::StripAsciiWhitespace(project_->rom_metadata.expected_hash));
  if (expected.empty() || current_rom_identity_.crc32.empty()) {
    return false;
  }
  return current_rom_identity_.Match(expected) == util::RomHashMatch::kMismatch;
}

std::string RomLifecycleManager::AdoptableRomHash() const {
  if (current_rom_identity_.crc32.empty()) {
    return {};
  }
  std::string expected = project_ ? std::string(absl::StripAsciiWhitespace(
                                        project_->rom_metadata.expected_hash))
                                  : std::string();
  if (absl::StartsWithIgnoreCase(expected, "0x")) {
    expected.erase(0, 2);
  }
  // Keep the project's CRC32 format for 8-char legacy hashes; use SHA-1
  // (when available) for SHA-1 or unrecognized expectations so launchers match.
  if (expected.size() == 8) {
    return current_rom_identity_.crc32;
  }
  return !current_rom_identity_.sha1.empty() ? current_rom_identity_.sha1
                                             : current_rom_identity_.crc32;
}

bool RomLifecycleManager::AdmitProjectPageTile16(
    const project::YazeProject& project, Rom* rom) {
  return rom::AdmitProjectExperimentalPageTile16(project, rom);
}

absl::Status RomLifecycleManager::CheckRomOpenPolicy(Rom* rom) {
  if (!project_ || !project_->project_opened() || !rom || !rom->is_loaded()) {
    return absl::OkStatus();
  }

  const auto target_info = GetRomTargetInfo(project_, rom->filename());
  if (!target_info.matches_build_output) {
    return absl::OkStatus();
  }

  if (bypass_build_output_open_once_) {
    bypass_build_output_open_once_ = false;
    return absl::OkStatus();
  }

  if (project_->rom_metadata.write_policy == project::RomWritePolicy::kAllow) {
    return absl::OkStatus();
  }

  const std::string editable_target = GetEditableTargetPath(target_info);
  if (toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("Project opened a build-output ROM; edit '%s' instead",
                        editable_target),
        ToastType::kError);
  }
  return absl::FailedPreconditionError(absl::StrFormat(
      "Loaded ROM '%s' matches the project's build output. Edit '%s' instead.",
      target_info.loaded_path.empty() ? rom->filename()
                                      : target_info.loaded_path,
      editable_target));
}

absl::Status RomLifecycleManager::CheckRomRebindPolicy(Rom* rom) {
  const auto open_status = CheckRomOpenPolicy(rom);
  if (!open_status.ok()) {
    return open_status;
  }
  if (!project_ || !project_->project_opened() || !rom || !rom->is_loaded() ||
      project_->rom_metadata.write_policy == project::RomWritePolicy::kAllow ||
      !project_->hack_manifest.loaded() ||
      project_->hack_manifest.build_pipeline().dev_rom.empty()) {
    return absl::OkStatus();
  }

  const std::string development_rom = project_->GetAbsolutePath(
      project_->hack_manifest.build_pipeline().dev_rom);
  if (!SessionCoordinator::PathsReferToSameBackingFile(rom->filename(),
                                                       development_rom)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Project source binding requires the manifest development ROM %s; "
        "cannot swap to %s. Keep editing the development ROM with Save ROM, "
        "then use Build Project. Save As copies do not change this source "
        "binding. The copy and project binding were kept.",
        development_rom, rom->filename()));
  }
  return absl::OkStatus();
}

absl::Status RomLifecycleManager::CheckRomWritePolicy(
    Rom* rom, const std::optional<std::string>& target_filename) {
  if (!project_ || !project_->project_opened()) {
    return absl::OkStatus();
  }

  const auto policy = project_->rom_metadata.write_policy;
  // Read-only is unconditional, unlike conflict policies. Check it before
  // editable-source, matching-hash, Save As and confirmation exemptions.
  if (policy == project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "ROM writes are disabled by the project's read-only policy");
  }
  const std::string target_path =
      target_filename.has_value()
          ? *target_filename
          : (rom && !rom->filename().empty() ? rom->filename()
                                             : current_rom_path_);
  const std::string source_path =
      rom && !rom->filename().empty() ? rom->filename() : current_rom_path_;
  const auto target_info = GetRomTargetInfo(project_, target_path);
  const auto source_info = GetRomTargetInfo(project_, source_path);
  if (target_info.matches_build_output) {
    if (policy == project::RomWritePolicy::kAllow) {
      return absl::OkStatus();
    }
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat(
              "ROM write blocked: '%s' is the project's build output",
              target_info.loaded_path.empty() ? target_path
                                              : target_info.loaded_path),
          ToastType::kError);
    }
    return absl::PermissionDeniedError(absl::StrFormat(
        "ROM write blocked: '%s' is the project's build output. Edit '%s' "
        "instead.",
        target_info.loaded_path.empty() ? target_path : target_info.loaded_path,
        GetEditableTargetPath(target_info)));
  }

  if ((source_info.matches_editable_target || HasEditableSource(source_path)) &&
      !source_info.matches_build_output) {
    return absl::OkStatus();
  }

  const std::string expected(
      absl::StripAsciiWhitespace(project_->rom_metadata.expected_hash));

  if (expected.empty() || current_rom_identity_.crc32.empty() ||
      current_rom_identity_.Match(expected) != util::RomHashMatch::kMismatch) {
    return absl::OkStatus();
  }

  if (policy == project::RomWritePolicy::kAllow) {
    return absl::OkStatus();
  }

  if (policy == project::RomWritePolicy::kBlock) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("ROM write blocked: expected hash %s, current %s",
                          expected, current_rom_identity_.crc32),
          ToastType::kError);
    }
    return absl::PermissionDeniedError(absl::StrFormat(
        "ROM write blocked by project write policy (expected %s, current %s)",
        expected, current_rom_identity_.crc32));
  }

  if (!bypass_rom_write_confirm_once_) {
    pending_rom_write_confirm_ = true;
    if (popup_manager_) {
      popup_manager_->Show(PopupID::kRomWriteConfirm);
    }
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat(
              "ROM hash mismatch (expected %s, current %s): confirmation "
              "required to save",
              expected, current_rom_identity_.crc32),
          ToastType::kWarning);
    }
    return absl::CancelledError("ROM write confirmation required");
  }

  return absl::OkStatus();
}

absl::Status RomLifecycleManager::CheckOracleRomSafetyPreSave(Rom* rom) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  if (!project_ || !project_->project_opened()) {
    return absl::OkStatus();
  }

  // An explicitly configured manifest is part of the project's save-safety
  // contract. Retry loading once in case the file was added or repaired on
  // disk after project open, and still block if it remains unavailable.
  if (!project_->hack_manifest_file.empty() &&
      !project_->hack_manifest.loaded()) {
    project_->ReloadHackManifest();
  }
  if (!project_->hack_manifest_file.empty() &&
      !project_->hack_manifest.loaded()) {
    const std::string manifest_path =
        project_->GetAbsolutePath(project_->hack_manifest_file);
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat(
              "Save blocked: configured hack manifest is unavailable: %s",
              manifest_path),
          ToastType::kError);
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Configured hack manifest is missing or malformed: %s", manifest_path));
  }

  RETURN_IF_ERROR(rom->AttachLyraPrivateReservation(project_->hack_manifest));

  if (!project_->hack_manifest.loaded() ||
      !project_->hack_manifest.HasProjectRegistry()) {
    return absl::OkStatus();
  }

  zelda3::OracleRomSafetyPreflightOptions options;
  options.require_water_fill_reserved_region = true;
  options.require_custom_collision_write_support = false;
  options.validate_water_fill_table = true;
  options.validate_custom_collision_maps = true;
  options.max_collision_errors = 6;

  const auto preflight = zelda3::RunOracleRomSafetyPreflight(rom, options);
  if (preflight.ok()) {
    return absl::OkStatus();
  }

  const auto& first = preflight.errors.front();
  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Oracle ROM safety [%s]: %s",
                                         first.code, first.message.c_str()),
                         ToastType::kError);
  }
  return preflight.ToStatus();
}

// =============================================================================
// ROM Write Confirmation State Machine
// =============================================================================

// =============================================================================
// Pending ROM save request
// =============================================================================

bool RomLifecycleManager::PendingRomSaveMatchesSession(size_t session_index,
                                                       Rom* rom) const {
  if (!pending_rom_save_.has_value()) {
    return false;
  }
  return pending_rom_save_->session_index == session_index &&
         pending_rom_save_->rom != nullptr && pending_rom_save_->rom == rom;
}

void RomLifecycleManager::CancelPendingRomSaveRequest() {
  pending_rom_save_.reset();
  ResetPendingSaveState();
}

void RomLifecycleManager::StartPendingRomSave(
    const std::optional<std::string>& save_as_filename, size_t session_index,
    Rom* rom) {
  CancelPendingRomSaveRequest();
  pending_rom_save_ =
      PendingRomSaveRequest{save_as_filename, session_index, rom};
}

void RomLifecycleManager::FinishPendingRomSaveAttempt(
    const absl::Status& status) {
  // A Cancelled status is resumable only while one of this request's explicit
  // confirmation dialogs is pending. Every other outcome is terminal and must
  // consume all one-shot bypasses so a later Ctrl+S cannot inherit consent.
  if (status.ok() || !absl::IsCancelled(status) ||
      !HasPendingRomSaveConfirmation()) {
    CancelPendingRomSaveRequest();
  }
}

std::optional<std::string> RomLifecycleManager::pending_rom_save_as_filename()
    const {
  if (!pending_rom_save_.has_value()) {
    return std::nullopt;
  }
  return pending_rom_save_->save_as_filename;
}

void RomLifecycleManager::ConfirmRomWrite() {
  bypass_rom_write_confirm_once_ = true;
  pending_rom_write_confirm_ = false;
}

void RomLifecycleManager::CancelRomWriteConfirm() {
  bypass_rom_write_confirm_once_ = false;
  pending_rom_write_confirm_ = false;
}

bool RomLifecycleManager::IsLockLeaseConfirmPending() const {
  if (!pending_lock_lease_confirm_) {
    return false;
  }
  if (lock_lease_confirm_deadline_ != std::chrono::steady_clock::time_point{} &&
      std::chrono::steady_clock::now() >= lock_lease_confirm_deadline_) {
    return false;
  }
  return true;
}

void RomLifecycleManager::SetLockLeaseConfirmPending(
    std::string details, std::chrono::seconds timeout) {
  pending_lock_lease_confirm_ = true;
  bypass_lock_lease_once_ = false;
  pending_lock_lease_details_ = std::move(details);
  lock_lease_confirm_deadline_ =
      timeout.count() > 0 ? std::chrono::steady_clock::now() + timeout
                          : std::chrono::steady_clock::time_point{};
}

// =============================================================================
// Pot Item Save Confirmation
// =============================================================================

void RomLifecycleManager::SetPotItemConfirmPending(int unloaded_rooms,
                                                   int total_rooms) {
  pending_pot_item_save_confirm_ = true;
  pending_pot_item_unloaded_rooms_ = unloaded_rooms;
  pending_pot_item_total_rooms_ = total_rooms;
}

RomLifecycleManager::PotItemSaveDecision
RomLifecycleManager::ResolvePotItemSaveConfirmation(
    PotItemSaveDecision decision) {
  pending_pot_item_save_confirm_ = false;
  pending_pot_item_unloaded_rooms_ = 0;
  pending_pot_item_total_rooms_ = 0;

  if (decision == PotItemSaveDecision::kCancel) {
    return decision;
  }

  if (decision == PotItemSaveDecision::kSaveWithoutPotItems) {
    suppress_pot_item_save_once_ = true;
  }
  bypass_pot_item_confirm_once_ = true;
  return decision;
}

// =============================================================================
// Backup Management
// =============================================================================

std::vector<RomFileManager::BackupEntry> RomLifecycleManager::GetRomBackups(
    Rom* rom) const {
  if (!rom || !rom_file_manager_) {
    return {};
  }
  return rom_file_manager_->ListBackups(rom->filename());
}

absl::Status RomLifecycleManager::PruneRomBackups(Rom* rom) {
  if (!rom) {
    return absl::FailedPreconditionError("No ROM loaded");
  }
  if (!rom_file_manager_) {
    return absl::FailedPreconditionError("No ROM file manager");
  }
  return rom_file_manager_->PruneBackups(rom->filename());
}

void RomLifecycleManager::ApplyDefaultBackupPolicy(bool enabled,
                                                   const std::string& folder,
                                                   int retention_count,
                                                   bool keep_daily,
                                                   int keep_daily_days) {
  if (!rom_file_manager_)
    return;
  rom_file_manager_->SetBackupBeforeSave(enabled);
  rom_file_manager_->SetBackupFolder(folder);
  rom_file_manager_->SetBackupRetentionCount(retention_count);
  rom_file_manager_->SetBackupKeepDaily(keep_daily);
  rom_file_manager_->SetBackupKeepDailyDays(keep_daily_days);
}

// =============================================================================
// Project editing work before ROM
// =============================================================================

namespace {

absl::Status CompareRomBaselineIdentity(
    const std::optional<RomBaselineIdentity>& captured,
    const std::optional<RomBaselineIdentity>& current) {
  if (!captured.has_value() && !current.has_value()) {
    return absl::OkStatus();
  }
  if (captured.has_value() != current.has_value()) {
    return absl::FailedPreconditionError(
        "The ROM session baseline changed while saving");
  }
  const RomBaselineIdentity& lhs = *captured;
  const RomBaselineIdentity& rhs = *current;
  if (lhs.hashes.crc32 != rhs.hashes.crc32 ||
      lhs.hashes.legacy_crc32 != rhs.hashes.legacy_crc32 ||
      lhs.hashes.sha1 != rhs.hashes.sha1 ||
      lhs.normalized_path != rhs.normalized_path ||
      lhs.editing_source_path != rhs.editing_source_path ||
      lhs.backing_sha256 != rhs.backing_sha256) {
    return absl::FailedPreconditionError(
        "The ROM session baseline changed while saving");
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status RomLifecycleManager::CompareBoundProjectPaths(
    const std::string& lhs, const std::string& rhs) {
  const bool lhs_empty = lhs.empty();
  const bool rhs_empty = rhs.empty();
  if (lhs_empty && rhs_empty) {
    return absl::OkStatus();
  }
  if (lhs_empty != rhs_empty) {
    return absl::FailedPreconditionError(
        "Project identity changed while saving");
  }
  if (!SessionCoordinator::PathsReferToSameBackingFile(lhs, rhs)) {
    return absl::FailedPreconditionError(
        "Project identity changed while saving");
  }
  return absl::OkStatus();
}

absl::StatusOr<RomLifecycleManager::ProjectEditingSaveBinding>
RomLifecycleManager::CaptureProjectEditingSaveBinding(
    size_t session_id, bool session_has_pending_rom_work,
    const project::YazeProject& live_project) const {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  if (session_coordinator_->GetActiveSessionId() != session_id) {
    return absl::FailedPreconditionError(
        "Project save must start on the active session");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (session == nullptr || session->session_id() != session_id) {
    return absl::FailedPreconditionError("No active ROM session");
  }

  ProjectEditingSaveBinding binding;
  binding.session_id = session_id;
  binding.project_snapshot = live_project;
  binding.session_has_pending_rom_work = session_has_pending_rom_work;
  binding.rom_object = &session->rom;
  binding.rom_baseline = session->rom_baseline;
  binding.rom_was_loaded_at_capture = session->rom.is_loaded();
  if (binding.rom_was_loaded_at_capture) {
    binding.rom_backing_path = session->rom.filename();
  }
  return binding;
}

absl::Status RomLifecycleManager::ValidateLiveProjectIdentity(
    const ProjectEditingSaveBinding& binding,
    const project::YazeProject& live_project) const {
  RETURN_IF_ERROR(CompareBoundProjectPaths(live_project.filepath,
                                           binding.project_snapshot.filepath));
  return ReacquireActiveProjectEditingSaveSession(binding).status();
}

absl::Status RomLifecycleManager::ValidateProjectEditingSaveBinding(
    const RomSession& session, const ProjectEditingSaveBinding& binding) {
  if (session.session_id() != binding.session_id) {
    return absl::FailedPreconditionError(
        "The requested ROM session is no longer available");
  }
  if (binding.rom_object == nullptr || &session.rom != binding.rom_object) {
    return absl::FailedPreconditionError(
        "The ROM session object changed while saving");
  }
  if (session.rom.is_loaded() != binding.rom_was_loaded_at_capture) {
    return absl::FailedPreconditionError(
        "The ROM session load state changed while saving");
  }
  if (binding.rom_was_loaded_at_capture) {
    RETURN_IF_ERROR(CompareBoundProjectPaths(session.rom.filename(),
                                             binding.rom_backing_path));
  }
  RETURN_IF_ERROR(
      CompareRomBaselineIdentity(binding.rom_baseline, session.rom_baseline));
  if (session.project_context.has_value()) {
    RETURN_IF_ERROR(CompareBoundProjectPaths(
        session.project_context->filepath, binding.project_snapshot.filepath));
  }
  return absl::OkStatus();
}

absl::StatusOr<RomSession*>
RomLifecycleManager::ReacquireActiveProjectEditingSaveSession(
    const ProjectEditingSaveBinding& binding) const {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  if (session_coordinator_->GetActiveSessionId() != binding.session_id) {
    return absl::FailedPreconditionError(
        "The active session changed while saving project work");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  if (session == nullptr || session->session_id() != binding.session_id) {
    return absl::FailedPreconditionError(
        "The ROM session is no longer available");
  }
  RETURN_IF_ERROR(ValidateProjectEditingSaveBinding(*session, binding));
  return session;
}

absl::Status RomLifecycleManager::SaveActiveProjectEditingWorkImpl(
    const ProjectEditingSaveBinding& binding, bool allow_dialogs,
    const ActiveProjectEditingSaveCallbacks& callbacks) {
  if (!callbacks.capture_editing_state || !callbacks.save_project_descriptor ||
      !callbacks.save_raw_project_file ||
      !callbacks.raw_draft_targets_current_project) {
    return absl::FailedPreconditionError(
        "Project editing save callbacks are incomplete");
  }

  ASSIGN_OR_RETURN(RomSession * session,
                   ReacquireActiveProjectEditingSaveSession(binding));

  RETURN_IF_ERROR(session->editors.CheckGfxSourceBlocksOtherDrafts(
      binding.project_snapshot, binding.session_has_pending_rom_work));
  ASSIGN_OR_RETURN(session, ReacquireActiveProjectEditingSaveSession(binding));

  if (!allow_dialogs) {
    RETURN_IF_ERROR(session->editors.ValidateSaveWithoutDialogs());
  }
  RETURN_IF_ERROR(session->editors.SaveGraphicsScratchAssets());
  ASSIGN_OR_RETURN(session, ReacquireActiveProjectEditingSaveSession(binding));

  RETURN_IF_ERROR(session->editors.SavePendingSpriteWork(allow_dialogs));
  ASSIGN_OR_RETURN(session, ReacquireActiveProjectEditingSaveSession(binding));

  RETURN_IF_ERROR(callbacks.capture_editing_state(binding));
  ASSIGN_OR_RETURN(session, ReacquireActiveProjectEditingSaveSession(binding));

  const bool project_dirty = session->project_dirty ||
                             session->editors.HasPendingProjectDraftChanges();
  const bool project_file_dirty =
      session->project_file_editor_state.initialized &&
      session->project_file_editor_state.modified;

  if (project_dirty && project_file_dirty) {
    ASSIGN_OR_RETURN(const bool targets_current,
                     callbacks.raw_draft_targets_current_project(binding));
    if (targets_current) {
      return absl::FailedPreconditionError(
          "Project settings and raw project file both have unsaved changes; "
          "use raw Save As to preserve the draft, then save project settings");
    }
  }

  if (project_dirty) {
    if (!binding.project_snapshot.project_opened() ||
        binding.project_snapshot.filepath.empty()) {
      return absl::FailedPreconditionError(
          "Project settings have no project file to save");
    }
    ASSIGN_OR_RETURN(session,
                     ReacquireActiveProjectEditingSaveSession(binding));
    RETURN_IF_ERROR(callbacks.save_project_descriptor(binding));
    ASSIGN_OR_RETURN(session,
                     ReacquireActiveProjectEditingSaveSession(binding));
  }

  if (project_file_dirty) {
    ASSIGN_OR_RETURN(session,
                     ReacquireActiveProjectEditingSaveSession(binding));
    RETURN_IF_ERROR(callbacks.save_raw_project_file(binding));
    ASSIGN_OR_RETURN(session,
                     ReacquireActiveProjectEditingSaveSession(binding));
  }

  return absl::OkStatus();
}

absl::Status RomLifecycleManager::SaveActiveProjectEditingWork(
    const ProjectEditingSaveBinding& binding, bool allow_dialogs,
    const ActiveProjectEditingSaveCallbacks& callbacks) {
  if (project_save_sequence_active_) {
    return absl::FailedPreconditionError(
        "A project save sequence is already in progress");
  }
  const bool saved_defer = defer_project_native_completion_;
  project_save_sequence_active_ = true;
  const absl::Cleanup cleanup = [this, saved_defer] {
    defer_project_native_completion_ = saved_defer;
    project_save_sequence_active_ = false;
  };
  return SaveActiveProjectEditingWorkImpl(binding, allow_dialogs, callbacks);
}

absl::Status RomLifecycleManager::SaveProjectWorkBeforeRomSave(
    const ProjectEditingSaveBinding& binding, bool allow_dialogs,
    const ActiveProjectEditingSaveCallbacks& callbacks) {
  if (project_save_sequence_active_) {
    return absl::FailedPreconditionError(
        "A project save sequence is already in progress");
  }
  const bool saved_defer = defer_project_native_completion_;
  project_save_sequence_active_ = true;
  defer_project_native_completion_ = binding.session_has_pending_rom_work;
  const absl::Cleanup cleanup = [this, saved_defer] {
    defer_project_native_completion_ = saved_defer;
    project_save_sequence_active_ = false;
  };
  return SaveActiveProjectEditingWorkImpl(binding, allow_dialogs, callbacks);
}

namespace {

bool ProjectRequiresNativeSaveIdentity(const project::YazeProject& project) {
  return !project.native_save_producer_file.empty() ||
         !project.native_save_transfer_proof_file.empty() ||
         !project.lyra_build_request_file.empty();
}

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
absl::StatusOr<ProjectSavedInputIdentity> CaptureNativeSavedBuildInputIdentity(
    const project::YazeProject& project,
    const std::string& editing_source_path) {
  if (project.filepath.empty() || editing_source_path.empty()) {
    return absl::FailedPreconditionError(
        "Native saved-input identity requires a project and editing source");
  }
  std::optional<std::string> expected_editable_rom;
  if (!project.rom_filename.empty()) {
    expected_editable_rom = project.GetAbsolutePath(project.rom_filename);
  }
  ASSIGN_OR_RETURN(
      const auto verified,
      core::ReadVerifiedCommittedNativeSaveIdentity(
          editing_source_path, project.filepath, expected_editable_rom));
  std::string canonical = absl::StrFormat("native:%llu:%s", verified.generation,
                                          verified.operation_id.c_str());
  ASSIGN_OR_RETURN(const auto descriptor_hash,
                   core::ComputeSourceArtifactFileSha256(project.filepath));
  canonical += "|" + descriptor_hash;
  ProjectSavedInputIdentity identity;
  identity.uses_native_receipt = true;
  identity.native_generation = verified.generation;
  identity.native_operation_id = verified.operation_id;
  identity.fingerprint_sha256 = core::ComputeSourceArtifactSha256(canonical);
  return identity;
}
#endif

absl::Status AppendConfiguredInputHash(std::string& canonical,
                                       const project::YazeProject& project,
                                       const std::string& relative_path) {
  if (relative_path.empty()) {
    return absl::OkStatus();
  }
  const std::string absolute = project.GetAbsolutePath(relative_path);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(absolute, ec) || ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Configured build input is missing or unreadable: %s", absolute));
  }
  ASSIGN_OR_RETURN(const auto hash,
                   core::ComputeSourceArtifactFileSha256(absolute));
  canonical += "|" + hash;
  return absl::OkStatus();
}

absl::StatusOr<ProjectSavedInputIdentity> CaptureGenericSavedBuildInputIdentity(
    const project::YazeProject& project) {
  if (project.filepath.empty()) {
    return absl::FailedPreconditionError(
        "Save the project before building or running");
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(project.filepath, ec) || ec) {
    return absl::FailedPreconditionError(
        "Save the project before building or running");
  }
  std::string canonical = "generic:";
  std::ifstream descriptor_input(project.filepath, std::ios::binary);
  if (!descriptor_input.is_open()) {
    return absl::FailedPreconditionError(
        "Cannot read saved project descriptor");
  }
  const std::string saved_descriptor{
      std::istreambuf_iterator<char>(descriptor_input),
      std::istreambuf_iterator<char>()};
  if (descriptor_input.bad()) {
    return absl::DataLossError("Failed to read saved project descriptor");
  }
  RETURN_IF_ERROR(project.ValidateSavedSourceBindings(saved_descriptor));
  // Bind persisted inputs, not workspace overlays or load-time UI metadata.
  canonical += core::ComputeSourceArtifactSha256(saved_descriptor);
  RETURN_IF_ERROR(AppendConfiguredInputHash(canonical, project,
                                            project.hack_manifest_file));
  if (!project.rom_filename.empty()) {
    const std::string rom_path = project.GetAbsolutePath(project.rom_filename);
    if (!std::filesystem::is_regular_file(rom_path, ec) || ec) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Project ROM is missing or unreadable: %s", rom_path));
    }
    ASSIGN_OR_RETURN(const auto rom_hash,
                     core::ComputeSourceArtifactFileSha256(rom_path));
    canonical += "|" + rom_hash;
  }
  RETURN_IF_ERROR(AppendConfiguredInputHash(canonical, project,
                                            project.lyra_build_request_file));
  if (project.hack_manifest.loaded()) {
    RETURN_IF_ERROR(AppendConfiguredInputHash(
        canonical, project, project.hack_manifest.build_pipeline().dev_rom));
    const std::string& manifest_script =
        project.hack_manifest.build_pipeline().build_script;
    if (!manifest_script.empty()) {
      const std::string absolute = project.GetAbsolutePath(manifest_script);
      std::error_code ec;
      if (std::filesystem::is_regular_file(absolute, ec) && !ec) {
        RETURN_IF_ERROR(
            AppendConfiguredInputHash(canonical, project, manifest_script));
      }
    }
  }
  ProjectSavedInputIdentity identity;
  identity.fingerprint_sha256 = core::ComputeSourceArtifactSha256(canonical);
  return identity;
}

}  // namespace

absl::StatusOr<RomLifecycleManager::ProjectOriginSnapshot>
RomLifecycleManager::ResolveProjectOriginSnapshot(size_t session_id) const {
  if (!session_coordinator_ || session_id == SIZE_MAX) {
    return absl::FailedPreconditionError("Invalid build origin session");
  }
  for (size_t index = 0; index < session_coordinator_->GetTotalSessionCount();
       ++index) {
    if (session_coordinator_->GetSessionId(index) != session_id) {
      continue;
    }
    auto* session =
        static_cast<RomSession*>(session_coordinator_->GetSession(index));
    if (session == nullptr) {
      break;
    }
    ProjectOriginSnapshot snapshot;
    snapshot.session_id = session_id;
    snapshot.session_open = true;
    snapshot.rom_baseline = session->rom_baseline;
    if (session->rom_baseline.has_value()) {
      snapshot.editing_source_path = session->rom_baseline->editing_source_path;
    } else if (session->rom.is_loaded()) {
      snapshot.editing_source_path = session->rom.filename();
    }
    if (session->project_context.has_value()) {
      snapshot.project_descriptor_path = session->project_context->filepath;
    }
    return snapshot;
  }
  return absl::NotFoundError("Build origin session is no longer available");
}

absl::Status RomLifecycleManager::ValidateActiveProjectOrigin(
    size_t expected_session_id) const {
  if (!session_coordinator_) {
    return absl::FailedPreconditionError("No session coordinator");
  }
  if (session_coordinator_->GetActiveSessionId() != expected_session_id) {
    return absl::FailedPreconditionError(
        "Build and Run require the originating project session to be active");
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> RomLifecycleManager::NeedsInitialNativeProjectSave(
    const project::YazeProject& project,
    const std::string& editing_source_path) const {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  if (ProjectRequiresNativeSaveIdentity(project)) {
    auto identity =
        CaptureNativeSavedBuildInputIdentity(project, editing_source_path);
    if (identity.ok())
      return false;
    if (!absl::IsNotFound(identity.status()))
      return identity.status();

    RETURN_IF_ERROR(core::CheckNativeSaveReceiptOwner(project.filepath));
    std::error_code error;
    const auto receipt = std::filesystem::symlink_status(
        project.filepath + ".native-save.json", error);
    if (error == std::errc::no_such_file_or_directory ||
        (!error && receipt.type() == std::filesystem::file_type::not_found)) {
      return true;
    }
    return absl::FailedPreconditionError(
        "Cannot establish a first native save over an existing or unreadable "
        "receipt without its save context");
  }
#endif
  return false;
}

absl::StatusOr<ProjectSavedInputIdentity>
RomLifecycleManager::CaptureSavedBuildInputIdentity(
    const project::YazeProject& project, const std::string& editing_source_path,
    bool native_save_completion_pending) const {
  if (native_save_completion_pending) {
    return absl::FailedPreconditionError(
        "Finish native save completion before building or running");
  }
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  if (editing_source_path.empty()) {
    if (ProjectRequiresNativeSaveIdentity(project)) {
      return absl::FailedPreconditionError(
          "Native save completion is required before building or running");
    }
    return CaptureGenericSavedBuildInputIdentity(project);
  }
  const auto native_identity =
      CaptureNativeSavedBuildInputIdentity(project, editing_source_path);
  if (native_identity.ok()) {
    return native_identity;
  }
  if (ProjectRequiresNativeSaveIdentity(project)) {
    if (absl::IsNotFound(native_identity.status())) {
      return absl::FailedPreconditionError(
          "Native save completion is required before building or running");
    }
    return native_identity.status();
  }
  if (absl::IsNotFound(native_identity.status())) {
    return CaptureGenericSavedBuildInputIdentity(project);
  }
  return native_identity.status();
#else
  if (ProjectRequiresNativeSaveIdentity(project)) {
    return absl::UnimplementedError(
        "Native save receipts require JSON support");
  }
  return CaptureGenericSavedBuildInputIdentity(project);
#endif
}

absl::Status RomLifecycleManager::SavedBuildInputIdentityMatchesLive(
    const ProjectSavedInputIdentity& captured,
    const project::YazeProject& project, const std::string& editing_source_path,
    bool native_save_completion_pending) const {
  ASSIGN_OR_RETURN(const auto live, CaptureSavedBuildInputIdentity(
                                        project, editing_source_path,
                                        native_save_completion_pending));
  if (live.uses_native_receipt != captured.uses_native_receipt ||
      live.fingerprint_sha256 != captured.fingerprint_sha256) {
    return absl::FailedPreconditionError(
        "Saved project inputs changed since the last build attempt");
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
