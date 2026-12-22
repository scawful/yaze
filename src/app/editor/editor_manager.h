#ifndef YAZE_APP_EDITOR_EDITOR_MANAGER_H
#define YAZE_APP_EDITOR_EDITOR_MANAGER_H

#define IMGUI_DEFINE_MATH_OPERATORS

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "app/editor/code/project_file_editor.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/core/editor_context.h"
#include "app/editor/core/event_bus.h"
#include "app/editor/editor.h"
#include "app/editor/layout/layout_coordinator.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/layout/window_delegate.h"
#include "app/editor/menu/activity_bar.h"
#include "app/editor/menu/menu_builder.h"
#include "app/editor/menu/menu_orchestrator.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/menu/ui_area_annotator.h"
#include "app/editor/session_restore.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/shell/coordinator/workspace_manager.h"
#include "app/editor/shell/feedback/feature_hint_manager.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/windows/dashboard_panel.h"
#include "app/editor/shell/windows/project_management_panel.h"
#include "app/editor/shell/windows/selection_properties_panel.h"
#include "app/editor/system/editor_activator.h"
#include "app/editor/system/editor_manager_interfaces.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/panel_host.h"
#include "app/editor/system/project_workflow_status.h"
#include "app/editor/system/proposal_drawer.h"
#include "app/editor/system/session/background_command_task.h"
#include "app/editor/system/session/project_manager.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/editor/system/session/rom_lifecycle_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/editor/ui/rom_load_options_dialog.h"
#include "app/emu/emulator.h"
#include "app/service/project_asset_watcher.h"
#include "app/startup_flags.h"
#include "core/gfx_sheet_source.h"
#include "core/local_update_channel.h"
#include "core/project.h"
#include "core/project_editor_lock.h"
#include "core/project_workspace.h"
#include "core/version_manager.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/log.h"
#include "yaze_config.h"
#include "zelda3/overworld/overworld.h"

// Forward declarations for gRPC-dependent types
namespace yaze {
class CanvasAutomationServiceImpl;
}

namespace yaze::core {
struct ProposalQueueEntry;
struct ProposalWorkspace;
}  // namespace yaze::core

namespace yaze::editor {
struct BeforeSavedFile;
struct BringInPage;
struct ItemHistory;
struct PrivateRomDiffView;
class ProposalInboxPanel;
class AgentEditor;
class AgentUiController;
namespace workflow {
class HackWorkflowBackend;
}  // namespace workflow
}  // namespace yaze::editor

namespace yaze {

// Forward declaration for AppConfig
struct AppConfig;

namespace editor {

struct AgentReviewActionChip;
std::optional<EditorType> ParseEditorTypeFromString(absl::string_view name);
class ScratchGraphicsReturn;
class EditorManagerLayoutTestPeer;
class ExpandedGraphicsLoadTestPeer;

/**
 * @class EditorManager
 * @brief The EditorManager controls the main editor window and manages the
 * various editor classes.
 *
 * The EditorManager class contains instances of various editor classes such as
 * AssemblyEditor, DungeonEditor, GraphicsEditor, MusicEditor, OverworldEditor,
 * PaletteEditor, ScreenEditor, and SpriteEditor. The current_editor_ member
 * variable points to the currently active editor in the tab view.
 *
 * EditorManager subscribes to EventBus events for session lifecycle
 * notifications (SessionSwitchedEvent, SessionCreatedEvent, etc.) and
 * updates cross-cutting concerns accordingly.
 */
class EditorManager : public ISessionConfigurator, public IEditorSwitcher {
  friend class EditorManagerLayoutTestPeer;
  friend class ExpandedGraphicsLoadTestPeer;
  friend class EditorManagerProjectSaveBindingTestPeer;

 public:
  struct UiSyncState {
    uint64_t frame_id = 0;
    int pending_editor_actions = 0;
    int pending_layout_actions = 0;
    bool layout_rebuild_pending = false;
  };

  enum class PotItemSaveDecision {
    kSaveWithPotItems,
    kSaveWithoutPotItems,
    kCancel
  };

  // Constructor and destructor must be defined in .cc file for std::unique_ptr
  // with forward-declared types
  EditorManager();
  ~EditorManager();

  void Initialize(gfx::IRenderer* renderer, const std::string& filename = "");

  // Processes startup flags to open a specific editor and panels.
  void OpenEditorAndPanelsFromFlags(const std::string& editor_name,
                                    const std::string& panels_str);

  // Apply startup actions based on AppConfig
  void ProcessStartupActions(const AppConfig& config);
  void ApplyStartupVisibility(const AppConfig& config);
  void SetStartupLoadHints(const AppConfig& config);

  void SetAssetLoadMode(AssetLoadMode mode);
  AssetLoadMode asset_load_mode() const { return asset_load_mode_; }

  absl::Status Update();
  void DrawMainMenuBar();

  // Host visibility/focus lifecycle hook (e.g., OS space switching).
  void HandleHostVisibilityChanged(bool visible);

  auto emulator() -> emu::Emulator& { return emulator_; }
  auto quit() const { return quit_; }
  auto version() const { return version_; }

  MenuBuilder& menu_builder() { return menu_builder_; }
  WorkspaceManager* workspace_manager() { return &workspace_manager_; }
  RightDrawerManager* right_drawer_manager() {
    return right_drawer_manager_.get();
  }
  const RightDrawerManager* right_drawer_manager() const {
    return right_drawer_manager_.get();
  }
  StatusBar* status_bar() { return &status_bar_; }
  UiAreaAnnotator* ui_area_annotator() { return &ui_area_annotator_; }
  ToastManager* toast_manager() { return &toast_manager_; }
  FeatureHintManager* feature_hint_manager() { return &feature_hint_manager_; }
  PopupManager* popup_manager() { return popup_manager_.get(); }
  // Native (macOS) menu mirrors these bindings; see native_menu_bridge.h.
  ShortcutManager* shortcut_manager() { return &shortcut_manager_; }
  WorkspaceWindowManager* GetWindowManager() { return &window_manager_; }
  WorkspaceWindowManager& window_manager() { return window_manager_; }
  const WorkspaceWindowManager& window_manager() const {
    return window_manager_;
  }
  SessionCoordinator* session_coordinator() {
    return session_coordinator_.get();
  }
  const SessionCoordinator* session_coordinator() const {
    return session_coordinator_.get();
  }
  [[deprecated("Use window_host() instead.")]] PanelHost* panel_host() {
    return window_host_.get();
  }
  [[deprecated("Use window_host() instead.")]] const PanelHost* panel_host()
      const {
    return window_host_.get();
  }
  WindowHost* window_host() { return window_host_.get(); }
  const WindowHost* window_host() const { return window_host_.get(); }

  // Layout offset calculation for dockspace adjustment
  // Delegates to LayoutCoordinator for cleaner separation of concerns
  float GetLeftLayoutOffset() const {
    return layout_coordinator_.GetLeftLayoutOffset();
  }
  float GetRightLayoutOffset() const {
    return layout_coordinator_.GetRightLayoutOffset();
  }
  float GetBottomLayoutOffset() const {
    return layout_coordinator_.GetBottomLayoutOffset();
  }

  absl::Status SetCurrentRom(Rom* rom);
  Rom* GetCurrentRom() const override {
    return session_coordinator_ ? session_coordinator_->GetCurrentRom()
                                : nullptr;
  }
  auto GetCurrentGameData() const -> zelda3::GameData* {
    return session_coordinator_ ? session_coordinator_->GetCurrentGameData()
                                : nullptr;
  }
  auto GetCurrentEditorSet() const -> EditorSet* {
    return session_coordinator_ ? session_coordinator_->GetCurrentEditorSet()
                                : nullptr;
  }
  auto GetCurrentEditor() const -> Editor* override { return current_editor_; }
  EditorContextSnapshot GetEditorContextSnapshot(const std::string& category);
  std::string GetCurrentRomHash() const {
    return rom_lifecycle_.current_rom_hash();
  }
  project::RomRole GetProjectRomRole() const {
    return current_project_.rom_metadata.role;
  }
  project::RomWritePolicy GetProjectRomWritePolicy() const {
    return current_project_.rom_metadata.write_policy;
  }
  std::string GetProjectExpectedRomHash() const {
    return current_project_.rom_metadata.expected_hash;
  }
  bool IsRomHashMismatch() const { return rom_lifecycle_.IsRomHashMismatch(); }
  bool IsRomIdentityMismatch() const {
    return rom_lifecycle_.IsRomIdentityMismatch();
  }
  /// Set the project's expected hash to the loaded ROM's identity (keeping the
  /// project's SHA-1 or CRC32 format), save the project file, and update the
  /// active session's project copy. Restores the old value on save failure.
  absl::Status AdoptCurrentRomHashForProject();
  /// Write `hash` as the project's expected hash, as AdoptCurrentRomHashForProject
  /// does for the hash it picks.
  absl::Status RecordProjectRomHash(
      const std::string& hash,
      absl::string_view reason = "gui: Adopt current ROM hash");

  // User opens (Open ROM, recent files, the web drop zone, backups) show ROM
  // load options for a raw ROM with no remembered choice. Startup,
  // test-harness, and automation opens pass kNoPrompt: they still apply a
  // remembered choice but never wait on the dialog. Backup copies pass
  // kAskBackupCopy: they ask like kAsk but stay out of Recent Files.
  enum class LoadOptionsPrompt { kAsk, kAskBackupCopy, kNoPrompt };

  struct ProjectOpenAttention {
    enum class Kind { kRomIdentityMismatch, kGraphicsSpecSha1Mismatch };

    Kind kind = Kind::kRomIdentityMismatch;
    std::string project_name;
    std::string project_filepath;
    std::string open_target_path;
    LoadOptionsPrompt prompt = LoadOptionsPrompt::kAsk;
    project::RomIdentityMismatchInfo rom_mismatch;
    std::string adopt_rom_hash;
    core::GfxSheetSource::SpecSha1MismatchInfo spec_mismatch;
    std::optional<std::string> expected_descriptor_bytes;
    bool can_adopt = false;
    std::string adopt_disabled_reason;
    std::string cancel_reason;
  };

  const std::optional<ProjectOpenAttention>& pending_project_open_attention()
      const {
    return pending_project_open_attention_;
  }
  bool has_pending_project_open_attention() const {
    return pending_project_open_attention_.has_value();
  }
  absl::Status AdoptPendingProjectOpenAttention();
  void CancelPendingProjectOpenAttention();

  struct DescriptorSaveConflict {
    std::string project_filepath;
    std::string disk_mtime;
    std::optional<std::string> pending_rom_hash_adoption;
    bool can_reload = true;
    std::string reload_disabled_reason;
    bool confirming_overwrite = false;
  };

  const std::optional<DescriptorSaveConflict>&
  pending_descriptor_save_conflict() const {
    return pending_descriptor_save_conflict_;
  }
  bool has_pending_descriptor_save_conflict() const {
    return pending_descriptor_save_conflict_.has_value();
  }
  absl::Status ReloadProjectAfterDescriptorConflict();
  void RequestOverwriteDescriptorConflict();
  absl::Status ConfirmOverwriteDescriptorConflict();
  void BackFromOverwriteDescriptorConflict();
  void CancelDescriptorConflict();

  std::vector<editor::RomFileManager::BackupEntry> GetRomBackups() const;
  // Those plus every other copy kept in the project's backup folder.
  std::vector<editor::RomFileManager::BackupEntry> GetRestorePoints() const;
  // Copies the saved file under a name. Pruning never removes it.
  absl::Status SaveRestorePoint(const std::string& name);
  bool IsRomBackupRestorePending() const;
  absl::Status RestoreRomBackup(const std::string& backup_path);
  absl::Status DiscardPendingRomBackupRestore();
  absl::Status PruneRomBackups();
  void ConfirmRomWrite();
  void CancelRomWriteConfirm();
  bool IsRomWriteConfirmPending() const {
    return rom_lifecycle_.IsRomWriteConfirmPending();
  }

  // Write conflict warning (ASM-owned address protection)
  const std::vector<core::WriteConflict>& pending_write_conflicts() const {
    return rom_lifecycle_.pending_write_conflicts();
  }
  void BypassWriteConflictOnce() { rom_lifecycle_.BypassWriteConflictOnce(); }
  void ClearPendingWriteConflicts();
  void SetCurrentEditor(Editor* editor) override {
    current_editor_ = editor;
    // Update ContentRegistry context for panel access
    ContentRegistry::Context::SetCurrentEditor(editor);
    // Update help panel's editor context for context-aware help
    if (right_drawer_manager_ && editor) {
      right_drawer_manager_->SetActiveEditor(editor->type());
    }
  }
  /// Stable workspace identity; unlike the UI index, it does not compact.
  size_t GetCurrentSessionId() const {
    return session_coordinator_ ? session_coordinator_->GetActiveSessionId()
                                : 0;
  }
  UICoordinator* ui_coordinator() { return ui_coordinator_.get(); }
  yaze::zelda3::Overworld* overworld() const;

  // Session management helpers (compact, zero-based UI ordering)
  size_t GetCurrentSessionIndex() const;

  // Get current session's feature flags (falls back to global if no session)
  core::FeatureFlags::Flags* GetCurrentFeatureFlags() {
    size_t current_index = GetCurrentSessionIndex();
    if (session_coordinator_ &&
        current_index < session_coordinator_->GetTotalSessionCount()) {
      auto* session = static_cast<RomSession*>(
          session_coordinator_->GetSession(current_index));
      if (session) {
        return &session->feature_flags;
      }
    }
    return &core::FeatureFlags::get();  // Fallback to global
  }

  void SetFontGlobalScale(float scale) {
    const float clamped = std::clamp(scale, 0.5f, 2.0f);
    user_settings_.prefs().font_global_scale = clamped;
    if (ImGui::GetCurrentContext() != nullptr) {
      ImGui::GetStyle().FontScaleMain = clamped;
    }
    auto status = user_settings_.Save();
    if (!status.ok()) {
      LOG_WARN("EditorManager", "Failed to save user settings: %s",
               status.ToString().c_str());
    }
  }

  UserSettings& user_settings() { return user_settings_; }
  const UserSettings& user_settings() const { return user_settings_; }

  // Workspace management (delegates to WorkspaceManager)
  void RefreshWorkspacePresets() { workspace_manager_.RefreshPresets(); }
  void SaveWorkspacePreset(const std::string& name);
  void LoadWorkspacePreset(const std::string& name);
  bool DeleteWorkspacePreset(const std::string& name);
  std::vector<std::string> GetWorkspacePresets() const;

  // Jump-to functionality for cross-editor navigation
  void SwitchToEditor(EditorType editor_type, bool force_visible = false,
                      bool from_dialog = false) override;
  void DismissEditorSelection() override;

  // True when an editor (not the dashboard picker) is in front of the user.
  bool HasOpenEditor() const;

  // True while something needs a new frame without user input: the emulator
  // or music playback, queued texture uploads, or queued deferred actions.
  // Controller idles otherwise.
  bool WantsContinuousFrames() const;

  // Panel-based editor registry
  static bool IsPanelBasedEditor(EditorType type);
  bool IsSidebarVisible() const {
    return ui_coordinator_ ? ui_coordinator_->IsPanelSidebarVisible() : false;
  }
  void SetSidebarVisible(bool visible) {
    if (ui_coordinator_) {
      ui_coordinator_->SetPanelSidebarVisible(visible);
    }
  }

  // Lazy asset loading helpers
  absl::Status EnsureEditorAssetsLoaded(EditorType type);
  absl::Status EnsureGameDataLoaded();

  // Session management
  void CreateNewSession();
  void DuplicateCurrentSession();
  void CloseCurrentSession();
  void RemoveSession(size_t index);

  // File > Close ROM. Closes the active ROM session even when it is the only
  // one (the app returns to the welcome surface). Unsaved work goes through
  // the kUnsavedSessionChanges confirmation first.
  void CloseRom();
  bool CanCloseRom() const;

  // File > Revert to Saved. Reloads the active ROM from its backing file,
  // discarding in-memory ROM edits after the kUnsavedSessionChanges
  // confirmation. Returns an error only when the revert cannot start or the
  // reload fails; returns OK while the confirmation is pending.
  absl::Status RevertRomToSaved();
  bool CanRevertRom() const;
  void SwitchToSession(size_t index);
  void RequestSwitchToSession(size_t index) override { SwitchToSession(index); }
  void RequestCloseSession(size_t index) override { RemoveSession(index); }
  void RequestOpenProject() override;
  void RequestOpenRomOrProject(const std::string& filepath) override;
  size_t GetActiveSessionCount() const;

  // Workspace layout management
  // Window management - inline delegation (reduces EditorManager bloat)
  void SaveWorkspaceLayout() { workspace_manager_.SaveWorkspaceLayout(); }
  void LoadWorkspaceLayout() { workspace_manager_.LoadWorkspaceLayout(); }
  void ResetWorkspaceLayout();
  void ShowAllWindows() {
    if (ui_coordinator_)
      ui_coordinator_->ShowAllWindows();
  }
  void HideAllWindows() {
    if (ui_coordinator_)
      ui_coordinator_->HideAllWindows();
  }

  // Layout presets (inline delegation)
  void LoadDeveloperLayout() { window_delegate_.LoadDeveloperLayout(); }
  void LoadDesignerLayout() { window_delegate_.LoadDesignerLayout(); }
  void LoadModderLayout() { window_delegate_.LoadModderLayout(); }

  // Panel layout presets (command palette accessible)
  void ApplyLayoutPreset(const std::string& preset_name);
  bool ApplyLayoutProfile(const std::string& profile_id);
  void CaptureTemporaryLayoutSnapshot();
  void RestoreTemporaryLayoutSnapshot(bool clear_after_restore = false);
  void ClearTemporaryLayoutSnapshot();

  // Named, session-scoped layout snapshots (in-memory, multi-slot).
  bool SaveLayoutSnapshotAs(const std::string& name);
  bool RestoreLayoutSnapshot(const std::string& name,
                             bool remove_after_restore = false);
  bool DeleteLayoutSnapshot(const std::string& name);
  std::vector<std::string> ListLayoutSnapshots() const;

  void ResetCurrentEditorLayout();
  bool HasPreviousEditorLayout() const;
  void RestorePreviousEditorLayout();

  // Helper methods
  std::string GenerateUniqueEditorTitle(EditorType type,
                                        size_t session_index) const;
  bool HasDuplicateSession(const std::string& filepath);
  void RenameSession(size_t index, const std::string& new_name);
  void Quit();
  bool CanTriggerUpdateAndRelaunch() const;
  absl::Status TriggerUpdateAndRelaunch();
  void PollExternalRomChangeForTest();
  void ReloadProjectRegistryIfChanged();
  bool auto_reload_clean_on_external_change() const {
    return auto_reload_clean_on_external_change_;
  }
  void SetAutoReloadCleanOnExternalChange(bool enabled) {
    auto_reload_clean_on_external_change_ = enabled;
  }
  void SetSessionRestorePathForTesting(const std::filesystem::path& path) {
    session_restore_path_override_ = path;
  }
  SessionRestoreState CaptureSessionRestoreState();
  std::pair<std::string, std::string> BuildLiveSyncStatusSegment() const;
  bool external_rom_dirty_conflict_pending() const {
    return external_rom_dirty_conflict_pending_;
  }
  absl::Status ReloadExternalRomNow();
  absl::Status DiscardAndReloadExternalRomNow();
  void RequestDiscardExternalRomReload();
  absl::Status ShowExternalRomDiff();
  void DismissExternalRomDiff() { show_external_rom_diff_ = false; }
  bool external_rom_diff_visible() const { return show_external_rom_diff_; }
  bool kept_external_rom_overwrite_prompt_pending() const {
    return kept_external_rom_overwrite_prompt_pending_;
  }
  bool pending_external_rom_save_overwrite_confirm() const {
    return pending_external_rom_overwrite_confirm_;
  }
  void ConfirmOverwriteExternalRomSave();
  // True when `dest_path` is the active session's ROM file and its on-disk
  // bytes differ from the revision this session loaded or last wrote. Checked
  // against the disk now, independent of the file-watcher flags.
  bool HasExternalRomConflictForDestination(const std::string& dest_path) const;
  void CancelOverwriteExternalRomSave();
  void KeepExternalRomEdits();

  bool HasPendingUnsavedSessionAction() const;
  std::string GetPendingUnsavedSessionActionPrompt() const;
  std::string GetPendingUnsavedSessionActionSaveLabel() const;
  std::string GetPendingUnsavedSessionActionContinueLabel() const;
  void ConfirmPendingUnsavedSessionActionSaveAndContinue();
  void ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  void CancelPendingUnsavedSessionAction();

  // Deferred action queue - actions executed safely on next frame
  // Use this to avoid modifying ImGui state during menu/popup rendering
  void QueueDeferredAction(std::function<void()> action) {
    deferred_actions_.push_back(std::move(action));
    pending_editor_deferred_actions_.fetch_add(1, std::memory_order_relaxed);
  }

  UiSyncState GetUiSyncStateSnapshot() const;

  // Public for SessionCoordinator to configure new sessions
  void ConfigureSession(RomSession* session) override;

#ifdef YAZE_WITH_GRPC
  void SetCanvasAutomationService(CanvasAutomationServiceImpl* service) {
    canvas_automation_service_ = service;
  }
#endif

  // UI visibility controls (public for MenuOrchestrator)
  // UI visibility controls - inline for performance (single-line wrappers
  // delegating to UICoordinator)
  void ShowImGuiDemo() {
    if (ui_coordinator_)
      ui_coordinator_->SetImGuiDemoVisible(true);
  }
  void ShowImGuiMetrics() {
    if (ui_coordinator_)
      ui_coordinator_->SetImGuiMetricsVisible(true);
  }

#if defined(YAZE_ENABLE_TESTING) || \
    (defined(IMGUI_ENABLE_TEST_ENGINE) && IMGUI_ENABLE_TEST_ENGINE)
  void ShowTestDashboard() {
    if (ui_coordinator_)
      ui_coordinator_->SetTestDashboardVisible(true);
  }
#endif

#ifdef YAZE_BUILD_AGENT_UI
  void ShowAIAgent();
  void ShowChatHistory();
  AgentEditor* GetAgentEditor();
  AgentUiController* GetAgentUiController() { return agent_ui_.get(); }
#else
  AgentEditor* GetAgentEditor() { return nullptr; }
  AgentUiController* GetAgentUiController() { return nullptr; }
#endif
#ifdef YAZE_BUILD_AGENT_UI
  // The Agent Proposals drawer is retired; proposals have one review list.
  void ShowProposalDrawer() { OpenProposalInbox(); }
#endif

  // ROM and Project operations (public for MenuOrchestrator)
  absl::Status LoadRom();
  // Normal Save includes project drafts. Explicit ROM writes remain SaveRom.
  absl::Status SaveCurrentSession(bool allow_dialogs = true);
  absl::Status SaveCurrentSessionAs();
  absl::Status SaveRom();
  absl::Status SaveRomAs(const std::string& filename);
  absl::Status ResumePendingRomSave();
  absl::Status OpenRomOrProject(
      const std::string& filename,
      LoadOptionsPrompt prompt = LoadOptionsPrompt::kAsk);
  // Main-thread semantic automation; returns JSON including actual identity.
  std::string ExecuteEditorControl(const std::string& request);
  absl::Status ExecuteAgentShowcaseAction(const AgentReviewActionChip& chip);
  void RefreshWorkflowActionsIfChanged();
  int workflow_refresh_count_for_test() const {
    return workflow_refresh_count_for_test_;
  }
  enum class ProjectViewMode { kWorkbench, kFocused };
  static std::string ProjectViewKey(std::string_view kind, int id,
                                    ProjectViewMode mode);
  void SaveProjectViewsOnExit();
  absl::Status CreateNewProject(
      const std::string& template_name = "Basic ROM Hack");
  absl::Status CreateNewProjectFromRom(
      const std::string& template_name, const std::string& rom_path,
      const std::string& project_name,
      const std::string& project_path = std::string());
  absl::Status FinalizeNewProject(
      const std::string& project_name,
      const std::string& project_path = std::string());
  absl::Status OpenProject();
  absl::Status CreateLyraTerrain();
  absl::Status OpenLyraTerrain();
  absl::Status OpenLyraTerrainFromPath(const std::string& path);
  // `allow_dialogs=false` refuses (never prompts) on a lock lease or newer
  // on-disk ROM. `retry_action` re-enters the caller after "Save Anyway".
  absl::Status SaveProject(bool allow_dialogs = true,
                           std::function<absl::Status()> retry_action = {});
  absl::Status ReviewCharacterPacket(std::string_view bytes);
  absl::Status SaveProposalDraft();
  // View > Proposal Workbench: opens the panel; pins it only on a proposal.
  void OpenProposalWorkbench();
  void DockProposalWorkbench(size_t session_id, bool open_window = true);
  void OpenProposalInbox();
  absl::Status OpenPrivateRomDiffForReview(
      const core::ProposalQueueEntry& entry);
  // The project's own file changed on disk: compare and merge it here.
  absl::Status OpenSavedFileChanges();
  // An older saved copy of this project, room by room and map by map.
  absl::Status CompareWithRestorePoint(
      const RomFileManager::BackupEntry& point);
  // Older versions of one room (kDungeon) or map (kOverworld).
  absl::Status OpenItemHistory(EditorType type, int id);
  void DrawPrivateRomDiffForReview();
  absl::Status SaveProjectAs();
  absl::Status SaveProjectAs(const std::string& filepath);
  absl::Status AutosaveActiveSession();
  absl::Status BuildCurrentProject();
  void QueueBuildCurrentProject();
  void CancelQueuedProjectBuild();
  absl::Status RunCurrentProject();
  // Reopens ROM load options for the active raw-ROM session.
  void ShowRomLoadOptions();
  bool IsRomLoadOptionsOpen() const { return show_rom_load_options_; }

  bool HasPendingPotItemSaveConfirmation() const {
    return rom_lifecycle_.HasPendingPotItemSaveConfirmation();
  }
  int pending_pot_item_unloaded_rooms() const {
    return rom_lifecycle_.pending_pot_item_unloaded_rooms();
  }
  int pending_pot_item_total_rooms() const {
    return rom_lifecycle_.pending_pot_item_total_rooms();
  }
  void ResolvePotItemSaveConfirmation(PotItemSaveDecision decision);
  absl::Status ImportProject(const std::string& project_path);
  absl::Status RepairCurrentProject();

  // Project management
  absl::Status LoadProjectWithRom(bool allow_dialogs = true);
  absl::Status SwapProjectRom(
      const std::string& rom_path,
      const std::optional<std::string>& expected_sha256 = std::nullopt);
  absl::Status ReloadProjectRom();
  absl::Status ApplyPatchedRomToActiveSession(Rom&& rom,
                                              const std::string& filepath);
  void SetEnsureHttpServerCallback(std::function<void(bool)> callback) {
    ensure_http_server_callback_ = std::move(callback);
  }
  project::YazeProject* GetCurrentProject() { return &current_project_; }
  const project::YazeProject* GetCurrentProject() const {
    return &current_project_;
  }
  // True only for the session whose project is currently restored into
  // current_project_. SessionCoordinator also performs transient switches
  // while drawing inactive sessions, so its active session is not sufficient
  // for routing project mutations or saves.
  bool IsCurrentProjectContextOwnedBySession(size_t session_id) const {
    return active_project_context_session_id_.has_value() &&
           *active_project_context_session_id_ == session_id;
  }
  void MarkCurrentProjectDirty();
  bool IsCurrentProjectDirty() const;
  bool CurrentSessionHasDrafts() const {
    return GetCurrentRom() &&
           SessionHasPendingUnsavedWork(GetCurrentSessionIndex());
  }
  // Focus changes presentation only. The live session retains its models,
  // layout, viewer cache and undo managers, including during rotation.
  bool TabletCanvasActive() const {
    return tablet_canvas_owner_ && current_editor_ == tablet_canvas_owner_ &&
           GetCurrentSessionId() == tablet_canvas_session_;
  }
  void SetTabletCanvas(bool enabled) {
    tablet_canvas_owner_ = enabled ? current_editor_ : nullptr;
    tablet_canvas_session_ = GetCurrentSessionId();
  }
  // Rebuilds the process-wide label provider from the current project; call
  // after mutating current_project_.resource_labels in place.
  void RefreshResourceLabelProvider();
  // Replaces the [custom_objects] filename list for one ID, binds it to the
  // owning session, marks the project dirty and re-runs custom-object slot
  // admission (including object_handler.asm source admission).
  absl::Status SetCurrentProjectCustomObjectFiles(
      size_t session_id, int object_id, std::vector<std::string> filenames);
  // Re-reads object_handler.asm after an explicit source edit.
  void RefreshCurrentProjectCustomObjectSlots();
  core::VersionManager* GetVersionManager() { return version_manager_; }

  // Show project management panel in right sidebar
  void ShowProjectManagement();

  // Show project file editor
  void ShowProjectFileEditor();
  ProjectFileEditor* project_file_editor() { return &project_file_editor_; }
  ProjectManagementPanel* project_management_panel() {
    return project_management_panel_.get();
  }

  // Native Window-menu actions are bound to the focused project viewport.
  bool CanDockProjectView(uintptr_t platform_window_id);
  absl::Status DockProjectView(uintptr_t platform_window_id);

 private:
  absl::Status SaveCurrentSessionImpl(bool allow_dialogs);
  absl::Status SaveProposalDraftImpl(bool export_feedback);
  absl::Status DrawRomSelector() = delete;  // Moved to UICoordinator
  void InitializeProposalWorkspace();
  struct ProposalQueueOwner {
    std::string project_filepath;
    std::filesystem::path queue_dir;
  };
  ProposalQueueOwner ResolveProposalQueueOwner(
      const core::ProposalWorkspace& workspace) const;
  absl::Status OpenProposalInboxForWorkspace(
      const core::ProposalWorkspace& workspace);
  absl::Status OpenProposalDraft(
      const std::filesystem::path& root,
      core::ProposalWorkspace* opened_workspace = nullptr);
  absl::Status OpenQueuedProposal(const core::ProposalQueueEntry& entry);
  absl::Status OpenQueuedProposalFromWorkbench(
      const core::ProposalWorkspace& workspace,
      const core::ProposalQueueEntry& entry);
  bool CanApplyQueuedProposal(const core::ProposalQueueEntry& entry);
  absl::Status ApplyQueuedProposal(const core::ProposalQueueEntry& entry);
  void PollProposalInbox();
  Editor* tablet_canvas_owner_ = nullptr;
  size_t tablet_canvas_session_ = 0;
  enum class ProjectViewPlacement { kDocked, kDetached };
  struct ProjectView {
    std::string kind;
    int id = -1;
    std::string key;
    std::string panel;
    std::string title;
    ProjectViewMode mode = ProjectViewMode::kWorkbench;
    ImGuiID dock_id = 0;
    uintptr_t platform_window_id = 0;
    bool visible = false;
    bool detached = false;
  };
  struct ProjectViewRecord {
    std::string kind;
    int id = -1;
    std::string panel;
    ProjectViewMode mode = ProjectViewMode::kWorkbench;
  };
  absl::Status OpenProjectView(
      const std::string& kind, int id, ProjectViewPlacement placement,
      bool focus, bool restore = false,
      std::optional<std::array<float, 4>> frame = std::nullopt,
      ProjectViewMode mode = ProjectViewMode::kWorkbench);
  absl::Status PlaceProjectView(
      size_t session_id, const char* panel_id, int slot,
      ProjectViewPlacement placement, bool focus, bool restore = false,
      std::optional<std::array<float, 4>> frame = std::nullopt);
  std::vector<ProjectView> GetProjectViews();
  std::optional<ProjectView> FindDetachedProjectView(
      uintptr_t platform_window_id);
  void RestoreProjectViews();
  std::optional<EditorType> ReadSavedProjectEditor() const;
  // The descriptor is part of the key so a replacement project in an
  // existing ROM session cannot inherit a different project's targets.
  std::map<std::pair<size_t, std::string>,
           std::map<std::string, ProjectViewRecord>>
      project_views_;
  std::string EnsureFocusedProjectViewPanel(size_t session_id,
                                            std::string_view kind, int id);
  struct StartupRoomTarget {
    std::pair<size_t, std::string> owner;
    int room;
  };
  std::optional<StartupRoomTarget> startup_room_target_;
  // DrawContextSensitivePanelControl removed - card control moved to sidebar

  // Optional loading_handle for WASM progress tracking (0 = create new)
  absl::Status LoadAssets(uint64_t loading_handle = 0);
  absl::Status LoadAssetsForMode(uint64_t loading_handle = 0);
  absl::Status LoadAssetsLazy(uint64_t loading_handle = 0);
  absl::Status InitializeEditorForType(EditorType type, EditorSet* editor_set,
                                       Rom* rom);
  void ResetAssetState(RomSession* session);
  void MarkEditorInitialized(RomSession* session, EditorType type);
  void MarkEditorLoaded(RomSession* session, EditorType type);
  void RestoreEditorLayoutAfterAssets(RomSession* session, EditorType type);
  void RestoreActiveEditorLayoutAfterAssets(RomSession* session);
  void EnforceProposalDungeonStartupLayout(size_t session_id, int target_room,
                                           const std::vector<int>& rooms,
                                           int graphics_entrance);
  Editor* GetEditorByType(EditorType type, EditorSet* editor_set) const;
  Editor* ResolveEditorForCategory(const std::string& category);
  void SyncEditorContextForCategory(const std::string& category);
  bool EditorRequiresGameData(EditorType type) const;
  bool EditorInitRequiresGameData(EditorType type) const;
  std::vector<EditorType> CollectEditorsToPreload(EditorSet* editor_set) const;

  // Testing system
  void InitializeTestSuites();
  void ApplyStartupVisibilityOverrides();
  void ApplyLayoutDefaultsMigrationIfNeeded();
  // Returns a preferred startup category. Honors the last-active category
  // (including Emulator). Never defaults to Emulator when nothing was saved.
  std::string GetPreferredStartupCategory(
      const std::string& saved_category,
      const std::vector<std::string>& available_categories) const;

  // Session event handlers (EventBus subscribers)
  void HandleSessionSwitched(size_t new_index, RomSession* session,
                             bool transient = false);
  void HandleSessionCreated(size_t index, RomSession* session);
  void HandleSessionClosed(size_t index);
  // Project editor lock ([rom] editor_lock_file): taken when a project opens,
  // released once no open session uses that project's lock path.
  std::string ResolveProjectEditorLockPath(
      const project::YazeProject& project) const;
  absl::Status AcquireProjectEditorLock(const project::YazeProject& project);
  void ReleaseUnusedProjectEditorLocks(
      std::optional<size_t> closing_index = std::nullopt);
  // [rom] adopt_hash_on_open: record the loaded ROM's hash when it no longer
  // matches the project's, so an agent's ROM write does not block the open.
  void MaybeAdoptRomHashOnOpen();
  // Initialization helpers (extracted from constructor for readability)
  void SubscribeToEvents();
  void InitializeSubsystems();
  void RegisterEditors();
  void RegisterEmulatorPanels();
  void InitializeServices();
  void SetupComponentCallbacks();
  // After a ROM or project loads: stay in the open editor, open the Settings
  // default editor, or show the editor picker, in that order.
  void ShowPostLoadSurface();
  // Applies load options remembered for the active ROM file to the runtime
  // flags. Call before assets load. False when none match the file and its
  // ZSCustomOverworld byte, or when a project owns the flags.
  bool ApplyRememberedRomLoadChoice();
  void AnnounceRememberedRomLoadChoice();
  // Ends a raw ROM open: shows the load options dialog when asked to, or the
  // post-load surface plus the remembered-choice toast.
  void FinishRawRomOpen(bool remembered_load_options,
                        bool ask_for_load_options);
  struct RomLoadOptionsOwner {
    size_t session_id;
    std::string rom_key;
    int zso_version_byte;
  };
  void BindRomLoadOptionsToCurrentSession();
  bool RomLoadOptionsMatchCurrentSession() const;
  bool RomLoadOptionsOwnerMatchesCurrentSession(
      const RomLoadOptionsOwner& owner) const;
  // Closes the dialog without applying options. When it still had an owner,
  // a toast says why, so the dialog never disappears without a reason.
  void CloseRomLoadOptions(const char* reason);
  void SetupDialogCallbacks();
  void MaybeEmitZScreamRomLoadHints();
  void SetupSidebarCallbacks();
  void InitializeShortcutSystem();
  void ProcessInput();
  void UpdateEditorState();
  void PollProjectWorkflowTasks();
  void ResetExternalRomWatch();
  void PollExternalRomChange();
  enum class ExternalRomOverwriteSaveTarget {
    kNone,
    kRom,
    kProject,
    kSession,
  };
  enum class RomReloadMode {
    kRefuseUnsaved,
    kDiscardUnsaved,
    // The caller holds the unsaved rooms and puts them back afterwards.
    kUnsavedRoomsHeld,
  };
  absl::Status ReloadProjectRomImpl(RomReloadMode mode,
                                    const std::string& expected_sha256 = "");
  // `expected_sha256` refuses a file that changed since it was checked.
  absl::Status ReloadExternalRomNowImpl(
      RomReloadMode mode, const std::string& expected_sha256 = "");
  bool HasUnsavedWorkForExternalReload() const;
  bool ShouldPromptBeforeExternalRomOverwrite() const;
  bool IsExternalRomOverwriteApprovedForDisk(const std::string& path) const;
  absl::Status RequireExternalRomOverwriteConfirmation(
      const std::string& dest_path, bool allow_dialogs,
      ExternalRomOverwriteSaveTarget target);
  absl::Status CheckExternalRomOverwriteBeforeSave(
      bool allow_dialogs, ExternalRomOverwriteSaveTarget target);
  // Re-checks the disk immediately before bytes are committed to `dest_path`.
  absl::Status CheckExternalRomOverwriteAtDestination(
      const std::string& dest_path, bool allow_dialogs,
      ExternalRomOverwriteSaveTarget target,
      const std::optional<std::string>& save_as_filename = std::nullopt);
  void ConsumeExternalRomOverwriteApproval();
  absl::Status SaveCurrentSessionBody(bool allow_dialogs);
  absl::Status SaveRomImpl(bool allow_dialogs,
                           ExternalRomOverwriteSaveTarget overwrite_target =
                               ExternalRomOverwriteSaveTarget::kRom);
  absl::Status SaveProjectImpl(bool allow_dialogs,
                               std::function<absl::Status()> retry_action);
  void DrawExternalRomReloadBanner();
  void DrawExternalRomDiffWindow();
  void DrawDiscardAndReloadPopup();
  void DrawExternalRomOverwriteConfirmPopup();
  void PollProjectAssets();
  void PollProjectRegistryChange(bool ignore_interval = false);
  // Refuses a save blocked by another editor's active lock lease. With
  // dialogs it arms a single-use "Save Anyway" toast that runs `retry_action`.
  absl::Status CheckOrPromptProjectSaveLease(
      bool allow_dialogs, std::function<absl::Status()> retry_action);
  void PollCanvasAnnotationsChange();
  void PollLocalUpdateChannel();
  struct StartupRestoreContext {
    bool hints_provided = false;
    std::string rom_file;
    std::string startup_editor;
    std::vector<std::string> open_panels;
    int jump_to_room = -1;
    std::vector<int> jump_to_rooms;
    int jump_to_map = -1;
    bool headless = false;
    bool service_mode = false;
  };
  std::filesystem::path ResolveSessionRestorePath() const;
  void RestoreSessionStateOnStartup(const StartupRestoreContext& context);
  void ApplyDungeonViewportSnapshot(
      const SessionRestoreState::DungeonViewport& snapshot);
  void ApplyOverworldViewportSnapshot(
      const SessionRestoreState::OverworldViewport& snapshot);
  void ApplyPendingSessionRestoreViewport(RomSession* session, EditorType type);
  void UpdateLiveSyncStatusBarSegment();
  void RecordOpenedProjectPath(const std::string& project_filepath,
                               bool allow_dialogs);
  void MaybeAdoptGraphicsSpecSha1OnOpen(size_t previous_session_count);
  void DrawInterface();
  void DrawSecondaryWindows();
  void DrawUiAreaAnnotatorOverlay();
  void UpdateSystemUIs();
  void RunEmulator();
  void RefreshHackWorkflowBackend();

  void HandleSessionRomLoaded(size_t index, Rom* rom);

  // UI action event handler (EventBus subscriber for UIActionRequestEvent)
  void HandleUIActionRequest(UIActionRequestEvent::Action action);

  bool quit_ = false;

  // Note: All show_* flags are being moved to UICoordinator
  // Access via ui_coordinator_->IsXxxVisible() or SetXxxVisible()

  // Workspace dialog flags (managed by EditorManager, not UI)
  bool show_workspace_layout = false;
  size_t session_to_rename_ = 0;
  char session_rename_buffer_[256] = {};

  // Note: Most UI visibility flags have been moved to UICoordinator
  // Access via ui_coordinator_->IsXxxVisible() or SetXxxVisible()

  // Agent proposal drawer
  ProposalDrawer proposal_drawer_;
  bool show_proposal_drawer_ = false;

  // Agent UI (chat + editor), no-op when agent UI is disabled. Never null:
  // allocated in the constructor and never reset.
  std::unique_ptr<AgentUiController> agent_ui_;

  // Project file editor
  ProjectFileEditor project_file_editor_;

  // Editor selection and the Welcome screen are managed by UICoordinator.
  std::unique_ptr<DashboardPanel> dashboard_panel_;
  RomLoadOptionsDialog rom_load_options_dialog_;
  bool show_rom_load_options_ = false;
  std::optional<RomLoadOptionsOwner> rom_load_options_owner_;
  StartupVisibility welcome_mode_override_ = StartupVisibility::kAuto;
  // False while the previous frame drew the editor surface. Drawers left open
  // by an editor close when the Welcome screen replaces that surface; drawers
  // opened on the Welcome screen (File > Settings, the drawers button,
  // Ctrl/Cmd+,, --editor=Settings) stay open. Starts true: at launch there is
  // no editor surface to leave.
  bool welcome_was_shown_ = true;
  StartupVisibility dashboard_mode_override_ = StartupVisibility::kAuto;
  StartupVisibility sidebar_mode_override_ = StartupVisibility::kAuto;
  AssetLoadMode asset_load_mode_ = AssetLoadMode::kFull;
  std::string startup_editor_hint_;
  std::vector<std::string> startup_panel_hints_;
  StartupRestoreContext startup_restore_context_;
  bool startup_session_restore_attempted_ = false;
  std::filesystem::path session_restore_path_override_;
  std::map<size_t, SessionRestoreState::DungeonViewport>
      pending_dungeon_viewport_restores_;
  std::map<size_t, SessionRestoreState::OverworldViewport>
      pending_overworld_viewport_restores_;

  // Properties panel for selection editing
  SelectionPropertiesPanel selection_properties_panel_;

  // Project management panel for version control and ROM management
  std::unique_ptr<ProjectManagementPanel> project_management_panel_;

  std::string version_ = "";
  absl::Status status_;
  emu::Emulator emulator_;

 public:
 private:
  std::shared_ptr<ScratchGraphicsReturn> scratch_visit_;
  Editor* current_editor_ = nullptr;
  // Tracks which session is currently active so delegators (menus, popups,
  // shortcuts) stay in sync without relying on per-editor context.

  gfx::IRenderer* renderer_ = nullptr;

  project::YazeProject current_project_;
  std::map<std::string, std::unique_ptr<core::ProjectEditorLock>>
      project_editor_locks_;
  struct PendingProjectRomSelection {
    std::string previous_path;
    std::string candidate_path;
  };
  std::optional<PendingProjectRomSelection> pending_project_rom_selection_;
  uint64_t project_rom_selection_generation_ = 0;
  bool pending_project_open_transition_ = false;
  std::optional<size_t> pending_project_open_previous_session_id_;
  std::string current_project_open_target_path_;
  LoadOptionsPrompt current_project_open_prompt_ = LoadOptionsPrompt::kAsk;
  std::optional<ProjectOpenAttention> staged_project_open_attention_;
  std::optional<ProjectOpenAttention> pending_project_open_attention_;
  std::function<void()> deferred_startup_action_;
  std::optional<DescriptorSaveConflict> pending_descriptor_save_conflict_;
  bool allow_external_descriptor_overwrite_once_ = false;
  // current_project_ is a stable-address working copy owned by the active
  // user-facing session. Stable IDs survive UI-index compaction.
  std::optional<size_t> active_project_context_session_id_;
  // The global FeatureFlags singleton is also rebound during transient frame
  // iteration, so track which session currently owns its value separately.
  std::optional<size_t> runtime_feature_flags_session_id_;
  // Non-owning view of the active session's VersionManager. Each RomSession
  // owns its manager so EditorSet dependency pointers remain valid while that
  // session is inactive.
  core::VersionManager* version_manager_ = nullptr;
  SharedClipboard shared_clipboard_;
  std::unique_ptr<PopupManager> popup_manager_;
  ToastManager toast_manager_;
  FeatureHintManager feature_hint_manager_;
  MenuBuilder menu_builder_;
  ShortcutManager shortcut_manager_;
  UserSettings user_settings_;

  // Registered windows unsubscribe during destruction. Declare the bus first
  // so it outlives the window manager and its panels.
  EventBus event_bus_;

  // New delegated components (dependency injection architecture)
  WorkspaceWindowManager
      window_manager_;  // Window management with session awareness
  std::unique_ptr<WindowHost> window_host_;
  EditorRegistry editor_registry_;
  std::unique_ptr<MenuOrchestrator> menu_orchestrator_;
  ProjectManager project_manager_;
  RomFileManager rom_file_manager_;
  std::unique_ptr<UICoordinator> ui_coordinator_;
  WindowDelegate window_delegate_;
  EditorActivator editor_activator_;
  std::unique_ptr<SessionCoordinator> session_coordinator_;
  std::unique_ptr<LayoutManager>
      layout_manager_;                    // DockBuilder layout management
  LayoutCoordinator layout_coordinator_;  // Facade for layout operations
  std::unique_ptr<RightDrawerManager>
      right_drawer_manager_;  // Right-side drawer system
  StatusBar status_bar_;      // Bottom status bar
  UiAreaAnnotator ui_area_annotator_;
  std::unique_ptr<ActivityBar> activity_bar_;
  WorkspaceManager workspace_manager_{&toast_manager_};

  emu::input::InputConfig BuildInputConfigFromSettings() const;
  void PersistInputConfig(const emu::input::InputConfig& config);
  void CaptureCurrentRomIdentity(bool preserve_editing_source = false);
  void RestoreCurrentRomIdentity();
  // Reloads of the active project's own session re-admit revision 5; any
  // other session, including a standalone ROM, keeps refusing it.
  void AdmitProjectSessionPageTile16(const RomSession& session, Rom* rom) const;
  void ApplyDefaultBackupPolicy();
  void CaptureRuntimeFeatureFlags();
  void CaptureActiveProjectEditingState();
  void CaptureActiveProjectContext();
  absl::Status PrepareActiveProjectEditorDraftsForSave(
      bool publish_lyra = true);
  void DetachActiveProjectContext();
  void BindProjectContextToSession(RomSession* session,
                                   const project::YazeProject& project);
  bool RestoreProjectContextForSession(RomSession* session);
  void RestoreProjectEditingStateForSession(RomSession* session);
  absl::Status SaveActiveProjectEditingWork(bool allow_dialogs = true);
  RomLifecycleManager::ActiveProjectEditingSaveCallbacks
  MakeActiveProjectEditingSaveCallbacks();
  void ApplyProjectSaveSettings(project::YazeProject* project,
                                bool include_recent_files);
  bool ProjectDescriptorMatchesDisk();
  bool IsPlanningOnlyProjectSave(const RomSession& session);
  absl::Status PrepareRawProjectFileSave(const std::string& filepath,
                                         const std::string& contents);
  absl::Status CommitRawProjectFileSave(const std::string& filepath,
                                        const std::string& contents);
  absl::Status ReplaceActiveSessionRom(Rom&& rom, const std::string& filepath);
  bool ProjectFileDraftTargetsCurrentProject() const;
  void RebaseCleanProjectFileDraft(const std::string& filepath);
  void RestoreProjectContextAfterFailedOpen(
      std::optional<size_t> previous_session_id);
  absl::Status DiscardProvisionalSessionCreatedSince(
      size_t previous_session_count);
  void StageDescriptorSaveConflict(
      std::optional<std::string> pending_rom_hash_adoption = std::nullopt);
  void RecordGuiRomAdoptionLedger(const std::string& project_filepath,
                                  const std::string& rom_path_input,
                                  const std::string& old_expected_hash,
                                  const std::string& new_expected_hash,
                                  const std::string& old_manifest_sha1,
                                  const std::string& new_manifest_sha1,
                                  const std::string& new_crc32,
                                  absl::string_view reason);
  void ApplyCurrentProjectRuntimeContext();
  absl::StatusOr<const project::YazeProject*>
  PrepareActiveProjectContextForSave();
  ProjectWorkflowStatus MakeBuildStatus(const std::string& summary,
                                        const std::string& detail,
                                        ProjectWorkflowState state,
                                        const std::string& output_tail = "",
                                        bool can_cancel = false) const;
  ProjectWorkflowStatus MakeRunStatus(const std::string& summary,
                                      const std::string& detail,
                                      ProjectWorkflowState state) const;
  absl::StatusOr<std::string> RunProjectBuildCommand();
  absl::StatusOr<std::string> ResolveProjectBuildCommand();
  absl::StatusOr<std::string> ResolveProjectRunTarget() const;
  absl::Status ValidateProjectBuildEditorReadiness() const;
  ProjectBuildPrepareInputs MakeProjectBuildPrepareInputs() const;
  ProjectRunPrepareInputs MakeProjectRunPrepareInputs() const;
  absl::Status CheckRomWritePolicy(
      const std::optional<std::string>& target_filename = std::nullopt);
  absl::Status CheckOracleRomSafetyPreSave(Rom* rom);
  // Holds the in-memory candidate and editor rollback state until publication.
  // Destroying it without Commit restores pending ROM/editor edits. Preparation
  // does not flush scratch assets, publish files, or mint a native Save receipt.
  struct PreparedRomSave {
    struct Transactions;
    PreparedRomSave(Rom* rom, const project::YazeProject& project,
                    RomLifecycleManager* lifecycle,
                    project::YazeProject* restore_project);
    ~PreparedRomSave();
    void Commit();

    Rom* rom;
    project::YazeProject project;
    bool lyra_a0_only = false;
    OverworldEditor* overworld_scratch = nullptr;
    GraphicsEditor* graphics_scratch = nullptr;
    std::filesystem::path collision_source;
    std::unique_ptr<Transactions> transactions;
  };
  enum class RomGraphicsSaveMode { kRomSheets, kSourceArtifacts };
  absl::StatusOr<std::unique_ptr<PreparedRomSave>> PrepareRomSave(
      const std::optional<std::string>& save_as_filename,
      RomGraphicsSaveMode graphics_mode = RomGraphicsSaveMode::kRomSheets);
  absl::Status SaveRomInternal(
      const std::optional<std::string>& save_as_filename,
      bool allow_dialogs = true,
      ExternalRomOverwriteSaveTarget overwrite_target =
          ExternalRomOverwriteSaveTarget::kRom);
  // rom_written=false records a project-only Save: the ROM is bound as it is
  // on disk and is never rewritten.
  // Moves names and dungeons in the project's list for swaps just saved.
  void PublishSavedRoomSwaps(const Rom& rom);
  absl::Status RecordCompletedNativeSave(const project::YazeProject& project,
                                         const std::string& saved_rom,
                                         bool save_as, bool rom_written = true);
  absl::Status CompletePendingProjectNativeSave();
  std::string NativeSaveEditingSourcePath() const;
  absl::Status RetireNativeSaveTransfer(
      const std::string& state, const std::string& editing_source_path = "");
  bool HasPendingRomSaveConfirmation() const;
  bool PendingRomSaveMatchesActiveSession() const;
  void FinishPendingRomSaveAttempt(const absl::Status& status);
  void CancelPendingRomSave(bool hide_popups = false);
  absl::Status StartPendingRomSave(
      const std::optional<std::string>& save_as_filename);
  absl::Status LoadRomInternal();
  bool ActivateExistingSessionForOpen(const std::string& filename);
  absl::Status OpenRomOrProjectInternal(
      const std::string& filename, bool allow_dialogs = true,
      LoadOptionsPrompt prompt = LoadOptionsPrompt::kAsk);
  // File > Open ROM once the picker returns a path.
  absl::Status LoadRomFromPath(const std::string& file_name);
  // Shared by File > Open ROM and the raw branch of OpenRomOrProject.
  // LoadRawRomForOpen reads the file and applies the project's open policy
  // before the ROM can replace a session. RecordRawRomOpen moves an opened ROM
  // to the top of Recent Files.
  absl::Status LoadRawRomForOpen(const std::string& filename, Rom* rom);
  void RecordRawRomOpen(const std::string& filename);
  friend class EditorManagerBringInTestPeer;
  friend class EditorManagerOpenPathTestPeer;
  absl::Status OpenProjectInternal();
  absl::Status ValidateLyraTerrainProjectContext() const;
  absl::Status ValidateProjectRomSelection(const std::string& rom_path);

  struct PendingUnsavedSessionAction {
    enum class Type {
      kOpenRomDialog,
      kOpenRomOrProjectPath,
      kOpenProjectDialog,
      kSwitchSession,
      kCloseSession,
      kCloseRom,
      kRevertRom,
      kQuit,
    };

    Type type = Type::kOpenRomDialog;
    size_t source_session_id = SIZE_MAX;
    size_t target_session_id = SIZE_MAX;
    std::string path;
    LoadOptionsPrompt load_options_prompt = LoadOptionsPrompt::kAsk;
  };

  std::optional<size_t> ResolveSessionIndexById(size_t session_id) const;
  bool MaybeGuardPendingSessionAction(PendingUnsavedSessionAction action);
  void ExecutePendingUnsavedSessionAction(
      const PendingUnsavedSessionAction& action);
  absl::Status RevertRomToSavedInternal();
  bool SessionHasPendingUnsavedWork(size_t session_index) const;
  bool SessionHasPendingRomWork(size_t session_index) const;
  bool HasAnySessionPendingUnsavedWork() const;
  bool HasPendingDungeonChangesForSession(size_t session_index) const;
  int PendingDungeonRoomCountForSession(size_t session_index) const;
  size_t PendingPaletteColorCountForSession(size_t session_index) const;
  int ModifiedSessionCount() const;
  std::string DescribePendingUnsavedWork(size_t session_index) const;
  std::string CompactPendingUnsavedWorkLabel(size_t session_index) const;
  std::string DescribeAllPendingUnsavedWork() const;

  float autosave_timer_ = 0.0f;
  bool settings_dirty_ = false;
  float settings_dirty_timestamp_ = 0.0f;
  bool pending_layout_defaults_reset_ = false;
  std::optional<PendingUnsavedSessionAction> pending_unsaved_session_action_;

  // ROM lifecycle state (hash, write policy, confirmation dialogs, backups)
  // Mutable because some const accessors delegate to it.
  mutable RomLifecycleManager rom_lifecycle_;

  // Deferred action queue - executed at the start of each frame
  std::vector<std::function<void()>> deferred_actions_;
  std::atomic<int> pending_editor_deferred_actions_{0};
  std::atomic<uint64_t> ui_sync_frame_id_{0};
  std::unique_ptr<GlobalEditorContext> editor_context_;
  std::unique_ptr<workflow::HackWorkflowBackend> hack_workflow_backend_;

  std::string watched_rom_path_;
  std::filesystem::file_time_type watched_rom_mtime_{};
  uintmax_t watched_rom_size_ = 0;
  bool has_watched_rom_fingerprint_ = false;
  bool external_rom_change_noticed_ = false;
  bool auto_reload_clean_on_external_change_ = false;
  bool external_rom_dirty_conflict_pending_ = false;
  bool kept_external_rom_overwrite_prompt_pending_ = false;
  bool allow_external_rom_overwrite_once_ = false;
  // Exact destination path and disk SHA-256 captured when the overwrite dialog
  // was raised; confirmation promotes these to `approved_*` so external edits
  // while the dialog is open invalidate approval and re-prompt.
  std::string approved_external_rom_disk_sha256_;
  std::string approved_external_rom_overwrite_path_;
  bool pending_external_rom_overwrite_confirm_ = false;
  std::string pending_external_rom_disk_sha256_;
  std::string pending_external_rom_overwrite_path_;
  int external_rom_save_depth_ = 0;
  std::string suppressed_external_rom_sha256_;
  std::string kept_external_rom_sha256_;
  ExternalRomOverwriteSaveTarget pending_external_rom_save_target_ =
      ExternalRomOverwriteSaveTarget::kNone;
  std::optional<std::string> pending_external_rom_save_as_filename_;
  bool show_external_rom_diff_ = false;
  int last_external_banner_frame_ = -1;
  int last_external_diff_frame_ = -1;
  std::string external_rom_diff_path_;
  std::string external_rom_diff_disk_sha256_;
  std::string external_rom_diff_error_;
  std::vector<std::pair<uint32_t, uint32_t>> external_rom_diff_ranges_;
  size_t external_rom_diff_total_bytes_ = 0;
  size_t external_rom_diff_disk_size_ = 0;
  size_t external_rom_diff_memory_size_ = 0;
  std::vector<uint8_t> external_rom_diff_disk_bytes_;
  std::chrono::steady_clock::time_point last_rom_poll_time_{};
  app::service::ProjectAssetWatcher project_asset_watcher_;
  std::chrono::steady_clock::time_point last_asset_poll_time_{};
  std::function<void(bool)> ensure_http_server_callback_;

  bool local_update_ready_ = false;
  core::LocalUpdateStatus cached_local_update_status_;
  std::chrono::steady_clock::time_point last_update_poll_time_{};

  struct WatchedRegistryFile {
    bool exists = false;
    uintmax_t size = 0;
    std::filesystem::file_time_type mtime{};
    bool operator==(const WatchedRegistryFile&) const = default;
  };
  std::string watched_registry_dir_;
  std::array<WatchedRegistryFile, 4> watched_registry_files_{};
  std::chrono::steady_clock::time_point last_registry_poll_time_{};
  bool in_registry_poll_ = false;
  std::chrono::steady_clock::time_point last_annotations_poll_time_{};

  bool was_project_editor_active_ = false;
  std::shared_ptr<PrivateRomDiffView> private_rom_diff_view_;
  // Without a base, every difference needs a choice.
  void LoadBringInRooms(const std::vector<uint8_t>* base,
                        const std::vector<uint8_t>& theirs,
                        const std::string& label, BringInPage& page);
  void DrawBringInRooms(BringInPage& page, bool same_session);
  void LoadBringInMaps(const std::vector<uint8_t>* base,
                       const std::vector<uint8_t>& theirs, BringInPage& page);
  void DrawBringInMaps(BringInPage& page, bool same_session);
  void ShowTheirRooms(const std::string& label, BringInPage& page);
  std::string BringInItemName(EditorType type, int id) const;
  void ShowBringInItem(EditorType type, int id);
  absl::Status SaveBringInRestorePoint(const BringInPage& page);
  void LoadComparisonPages(PrivateRomDiffView& view, const std::string& label);
  std::shared_ptr<ItemHistory> StartItemHistory(EditorType type, int id) const;
  std::shared_ptr<ItemHistory> OpenedItemHistory() const;
  // Reads the next saved copy and lists the item if its content is new.
  void ReadItemHistory(ItemHistory& history);
  void DrawItemHistory(ItemHistory& history, bool same_session);
  void EndBringIn(size_t session_id);
  // The comparison with the project's changed file, or null. It stays in force
  // for the next save after its window closes.
  std::shared_ptr<BringInPage> SavedFileChangesPage() const;
  // Continues the open project from the file another writer changed, with the
  // unsaved rooms on top, so a save overwrites nothing of theirs. Undo then
  // steps back one kept room at a time, to their version. A failure leaves the
  // project as it was. Does nothing without SavedFileChangesPage().
  // `retry` runs if the user has to confirm a project lock first.
  absl::Status MoveOntoSavedFile(std::function<absl::Status()> retry);
  absl::Status ReturnToBeforeSavedFile(BeforeSavedFile& before);
  // Ends MoveOntoSavedFile once its save has: a save that failed or was
  // cancelled puts the open project and its Undo history back.
  absl::Status SettleSavedFile(const absl::Status& save_status);
  std::shared_ptr<BeforeSavedFile> before_saved_file_;
  void ClosePrivateRomDiff();
  void CloseSavedFileChanges();
  ProposalInboxPanel* proposal_inbox_ = nullptr;  // Owned by window_manager_.
  std::string proposal_queue_origin_project_;
  struct ReviewedOverworldPacket {
    size_t session;
    std::string project;
    std::string queue_revision;
    std::string packet_sha256;
  };
  std::optional<ReviewedOverworldPacket> reviewed_overworld_packet_;
  bool workflow_refresh_cached_ = false;
  bool workflow_project_opened_ = false;
  std::string workflow_project_filepath_;
  Rom* workflow_rom_ptr_ = nullptr;
  bool workflow_rom_loaded_ = false;
  size_t workflow_session_id_ = 0;
  int workflow_refresh_count_for_test_ = 0;

#ifdef YAZE_WITH_GRPC
  CanvasAutomationServiceImpl* canvas_automation_service_ = nullptr;
#endif

  // RAII helper for clean session context switching
  class SessionScope {
   public:
    SessionScope(EditorManager* manager, size_t session_index);
    ~SessionScope();

   private:
    EditorManager* manager_;
    Rom* prev_rom_;
    EditorSet* prev_editor_set_;
    size_t prev_session_index_;
  };

  void ConfigureEditorDependencies(EditorSet* editor_set, Rom* rom,
                                   size_t session_id);
  void SyncLayoutScopeFromCurrentProject();
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_EDITOR_MANAGER_H
