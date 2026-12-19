#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROJECT_MANAGEMENT_PANEL_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROJECT_MANAGEMENT_PANEL_H_

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/hack/workflow/build_log_view.h"
#include "app/editor/system/session/project_workflow_status.h"
#include "app/net/update_checker.h"
#include "core/local_update_channel.h"
#include "core/project.h"
#include "core/version_manager.h"
#include "util/build_identity.h"

namespace yaze {

class Rom;

namespace editor {

class ToastManager;

/**
 * @class ProjectManagementPanel
 * @brief Panel for managing project settings, ROM versions, and snapshots
 *
 * Displayed in the right sidebar when a project is loaded. Features:
 * - Project overview (name, ROM file, paths)
 * - ROM version management (swap ROMs, reload)
 * - Git/snapshot integration for versioning
 * - Quick access to project configuration
 */
class ProjectManagementPanel {
  friend class ProjectUiTestPeer;
  friend class ProjectManagementPanelBufferTestPeer;

 public:
  ProjectManagementPanel() = default;

  // Dependencies
  void SetProject(project::YazeProject* project, bool dirty = false);
  void SetVersionManager(core::VersionManager* manager) {
    version_manager_ = manager;
  }
  void SetRom(Rom* rom);
  void SetToastManager(ToastManager* manager) { toast_manager_ = manager; }

  // Callbacks for actions that need EditorManager
  using SwapRomCallback = std::function<void()>;
  using ReloadRomCallback = std::function<void()>;
  using AutoReloadGetter = std::function<bool()>;
  using AutoReloadSetter = std::function<void(bool)>;
  using SaveProjectCallback = std::function<absl::Status()>;
  using BuildProjectCallback = std::function<void()>;
  using CancelBuildCallback = std::function<void()>;
  using RunProjectCallback = std::function<void()>;
  using BrowseFolderCallback = std::function<void(const std::string& type)>;
  using FeatureFlagsChangedCallback = std::function<void()>;
  using HasUnsavedEditsCallback = std::function<bool()>;
  using UpdateSaveBeforeRelaunchCallback = std::function<absl::Status()>;
  using UpdateRelaunchCallback = std::function<absl::Status(
      const core::LocalUpdateStatus& status, bool is_rollback)>;

  void SetSwapRomCallback(SwapRomCallback cb) { swap_rom_callback_ = cb; }
  void SetReloadRomCallback(ReloadRomCallback cb) { reload_rom_callback_ = cb; }
  void SetAutoReloadCallbacks(AutoReloadGetter getter,
                              AutoReloadSetter setter) {
    auto_reload_getter_ = std::move(getter);
    auto_reload_setter_ = std::move(setter);
  }
  void SetSaveProjectCallback(SaveProjectCallback cb) {
    save_project_callback_ = cb;
  }
  void SetBuildProjectCallback(BuildProjectCallback cb) {
    build_project_callback_ = std::move(cb);
  }
  void SetCancelBuildCallback(CancelBuildCallback cb) {
    cancel_build_callback_ = std::move(cb);
  }
  void SetRunProjectCallback(RunProjectCallback cb) {
    run_project_callback_ = std::move(cb);
  }
  void SetBrowseFolderCallback(BrowseFolderCallback cb) {
    browse_folder_callback_ = cb;
  }
  void SetFeatureFlagsChangedCallback(FeatureFlagsChangedCallback cb) {
    feature_flags_changed_callback_ = std::move(cb);
  }
  void SetHasUnsavedEditsCallback(HasUnsavedEditsCallback cb) {
    has_unsaved_edits_callback_ = std::move(cb);
  }
  void SetUpdateSaveBeforeRelaunchCallback(
      UpdateSaveBeforeRelaunchCallback cb) {
    update_save_before_relaunch_callback_ = std::move(cb);
  }
  void SetUpdateRelaunchCallback(UpdateRelaunchCallback cb) {
    update_relaunch_callback_ = std::move(cb);
  }
  void SetUpdateChannelDirOverride(std::filesystem::path dir,
                                   std::string running_sha256_override = {}) {
    update_channel_dir_override_ = std::move(dir);
    running_sha256_override_ = std::move(running_sha256_override);
    update_status_checked_ = false;
  }
  void SetUpdateBuildIdentityOverride(util::BuildIdentity identity) {
    running_build_identity_override_ = std::move(identity);
  }
  void RefreshUpdateStatus(bool show_toast = false);
  void FocusSoftwareUpdateSection() { scroll_to_update_section_ = true; }
  const std::optional<absl::StatusOr<core::LocalUpdateStatus>>& update_status()
      const {
    return update_status_;
  }
  const std::string& update_action_message() const {
    return update_action_message_;
  }
  void SetBuildStatus(const ProjectWorkflowStatus& status) {
    build_status_ = status;
  }
  void SetRunStatus(const ProjectWorkflowStatus& status) {
    run_status_ = status;
  }
  void SetBuildLogOutput(const std::string& output) {
    build_log_view_.SetLog(output);
  }

  bool IsProjectDirty() const { return project_dirty_; }
  void SetProjectDirty(bool dirty) { project_dirty_ = dirty; }
  absl::Status SaveProjectEdits();

  // Main draw entry point
  void Draw();

 private:
  void DrawProjectOverview();
  void DrawCapabilityProfile();
  void DrawStorageLocations();
  void DrawRomManagement();
  void DrawVersionControl();
  void DrawSnapshotHistory();
  void DrawQuickActions();
  void DrawSoftwareUpdateSection();
  void ReloadProjectBuffers();
  bool HasUnsavedEdits() const;
  bool CanSaveBeforeUpdate() const;
  void RequestInstallAndRelaunch();
  void RequestRollbackToPrevious();
  void ConfirmPendingUpdateAction(bool save_first);
  void ExecuteInstallAndRelaunch();
  void ExecuteRollbackToPrevious();
  void StartRemoteReleaseCheck(const std::string& current_version);
  void DrawRemoteReleaseUpdateSection(const std::string& current_version,
                                      const std::string& current_channel);
  const project::ProjectCapabilityReport& EnsureCapabilityReport();
  void InvalidateCapabilityReport() { capability_report_dirty_ = true; }
  void NotifyFeatureFlagsChanged();

  project::YazeProject* project_ = nullptr;
  core::VersionManager* version_manager_ = nullptr;
  Rom* rom_ = nullptr;
  ToastManager* toast_manager_ = nullptr;

  // Callbacks
  SwapRomCallback swap_rom_callback_;
  ReloadRomCallback reload_rom_callback_;
  AutoReloadGetter auto_reload_getter_;
  AutoReloadSetter auto_reload_setter_;
  SaveProjectCallback save_project_callback_;
  BuildProjectCallback build_project_callback_;
  CancelBuildCallback cancel_build_callback_;
  RunProjectCallback run_project_callback_;
  BrowseFolderCallback browse_folder_callback_;
  FeatureFlagsChangedCallback feature_flags_changed_callback_;
  HasUnsavedEditsCallback has_unsaved_edits_callback_;
  UpdateSaveBeforeRelaunchCallback update_save_before_relaunch_callback_;
  UpdateRelaunchCallback update_relaunch_callback_;

  enum class PendingUpdateAction {
    kNone,
    kInstallAndRelaunch,
    kRollbackToPrevious,
  };

  // Software update & channel state
  struct RemoteUpdateCheckState {
    std::mutex mutex;
    bool in_flight = false;
    std::optional<absl::StatusOr<net::RemoteReleaseInfo>> result;
  };
  std::filesystem::path update_channel_dir_override_;
  std::string running_sha256_override_;
  std::optional<util::BuildIdentity> running_build_identity_override_;
  std::optional<absl::StatusOr<core::LocalUpdateStatus>> update_status_;
  bool update_status_checked_ = false;
  bool scroll_to_update_section_ = false;
  PendingUpdateAction pending_update_action_ = PendingUpdateAction::kNone;
  std::string update_action_message_;
  bool update_action_is_error_ = false;
  std::shared_ptr<RemoteUpdateCheckState> remote_update_state_;
  bool remote_include_prereleases_ = false;
  bool remote_prerelease_default_initialized_ = false;

  // Snapshot creation UI state
  char snapshot_message_[256] = {};
  bool show_snapshot_dialog_ = false;

  // History cache
  std::vector<std::string> history_cache_;
  bool history_dirty_ = true;

  // Project edit state
  bool project_dirty_ = false;
  bool custom_run_preset_selected_ = false;
  std::array<char, 256> name_buffer_{};
  std::array<char, 256> author_buffer_{};
  std::array<char, 1024> description_buffer_{};
  std::array<char, 512> code_buffer_{};
  std::array<char, 512> assets_buffer_{};
  std::string build_buffer_;
  std::string script_buffer_;
  std::string run_buffer_;

  ProjectWorkflowStatus build_status_;
  ProjectWorkflowStatus run_status_;
  workflow::BuildLogView build_log_view_;

  std::optional<project::ProjectCapabilityReport> capability_report_;
  const project::YazeProject* capability_report_project_ = nullptr;
  const Rom* capability_report_rom_ = nullptr;
  std::string capability_report_signature_;
  bool capability_report_dirty_ = true;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SHELL_WINDOWS_PROJECT_MANAGEMENT_PANEL_H_
