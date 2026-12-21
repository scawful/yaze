#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_DASHBOARD_PANEL_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_DASHBOARD_PANEL_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/editor.h"
#include "app/editor/system/session/project_workflow_status.h"
#include "app/gui/app/editor_layout.h"
#include "core/project.h"
#include "imgui/imgui.h"

namespace yaze {
namespace editor {

class IEditorSwitcher;

struct DashboardSnapshot {
  // Project identity
  bool has_project = false;
  std::string project_name;
  std::string project_filepath;
  std::string project_format;
  std::string author;
  std::string description;
  std::string project_version;
  std::string project_yaze_version;
  std::string running_yaze_version;
  std::string last_modified;
  bool project_dirty = false;
  bool is_private_draft = false;
  bool is_bundle = false;
  std::string bundle_name;

  // ROM & safety
  bool has_rom = false;
  std::string rom_filename;
  std::string rom_filepath;
  std::string rom_title;
  size_t rom_size_bytes = 0;
  bool rom_dirty = false;
  project::RomRole rom_role = project::RomRole::kDev;
  project::RomWritePolicy write_policy = project::RomWritePolicy::kWarn;
  std::string expected_hash;
  std::string actual_rom_hash;
  std::string actual_rom_sha1;
  bool rom_hash_mismatch = false;
  bool rom_identity_mismatch = false;
  bool editor_lock_configured = false;
  bool editor_lock_held = false;
  std::string editor_lock_path;
  bool has_pending_write_confirm = false;
  bool has_external_rom_conflict = false;

  // Build & run
  std::string build_script;
  std::string build_target;
  std::string output_rom_path;
  std::string asm_entry_point;
  std::string run_script;
  int build_number = 0;
  ProjectWorkflowStatus build_status;
  ProjectWorkflowStatus run_status;
  bool has_build_log = false;

  // Capabilities & integrations
  project::ProjectCapabilityTier opted_in_tier =
      project::ProjectCapabilityTier::kVanilla;
  project::ProjectCapabilityTier effective_tier =
      project::ProjectCapabilityTier::kVanilla;
  bool has_unopted_expansions = false;
  bool has_hack_manifest = false;
  std::string hack_manifest_name;
  bool is_oracle_compatible = false;
  bool has_z3dk_config = false;
  std::string z3dk_preset;
  bool has_planning_file = false;
  std::string planning_file;
  bool has_custom_collision = false;
  bool has_source_spec = false;
  size_t reserved_sheet_count = 0;
  size_t flagged_sheet_count = 0;
  bool experimental_page_tile16 = false;

  // Attention / health / VCS
  std::vector<std::string> missing_files;
  bool proposal_inbox_available = false;
  int proposal_inbox_count = -1;
  bool git_initialized = false;
  std::string git_head_hash;
  int open_session_count = 1;
};

struct DashboardActions {
  std::function<void()> on_save;
  std::function<void()> on_build;
  std::function<void()> on_cancel_build;
  std::function<void()> on_run;
  std::function<void()> on_open_project_management;
  std::function<void()> on_edit_project_file;
  std::function<void()> on_open_proposals;
  std::function<void()> on_show_build_log;
  std::function<void()> on_open_settings;
  std::function<void()> on_open_project;
  std::function<void(const std::string&)> on_copied;
};

class DashboardPanel {
 public:
  using SnapshotProvider =
      std::function<DashboardSnapshot(bool refresh_expensive)>;

  explicit DashboardPanel(IEditorSwitcher* editor_switcher);
  ~DashboardPanel() = default;

  void SetSnapshotProvider(SnapshotProvider provider) {
    snapshot_provider_ = std::move(provider);
    needs_expensive_refresh_ = true;
  }
  void SetActions(DashboardActions actions) { actions_ = std::move(actions); }

  void Draw();

  void Show() {
    if (!show_) {
      needs_expensive_refresh_ = true;
    }
    show_ = true;
  }
  void Hide() { show_ = false; }
  bool IsVisible() const { return show_; }
  bool* visibility_flag() { return &show_; }

  void MarkRecentlyUsed(EditorType type);
  std::optional<EditorType> MostRecentEditor() const {
    if (recent_editors_.empty()) {
      return std::nullopt;
    }
    return recent_editors_.front();
  }
  // Parses the recent-editors file body. Pure and static so the validation
  // rules are testable without touching the user's real config directory,
  // which LoadFileFromConfigDir/SaveFile resolve through PlatformPaths.
  static std::vector<EditorType> ParseRecentEditors(const std::string& data,
                                                    size_t max_entries);
  static std::string FormatRomSize(size_t bytes);
  static std::string ShortHash(const std::string& hash, size_t len = 8);
  static std::string BasenameForDisplay(const std::string& path);
  static std::vector<std::string> BuildAttentionSummary(
      const DashboardSnapshot& snapshot);
  static int CountAttentionItems(const DashboardSnapshot& snapshot);
  static int ComputeCompactColumnCount(float avail_width, float min_chip_width,
                                       float spacing, int max_columns,
                                       int item_count);

  void LoadRecentEditors();
  void SaveRecentEditors();
  void ClearRecentEditors();

 private:
  struct EditorInfo {
    std::string name;
    std::string icon;
    std::string description;
    std::string shortcut;
    EditorType type;
    bool recently_used = false;
    bool requires_rom = true;
  };

  void RefreshSnapshot(bool force_expensive);
  void Dismiss();
  void CopyWithFeedback(const std::string& value, const char* label);

  void DrawProjectHeader();
  void DrawQuickActions();
  void DrawAttentionBanner();
  void DrawCompactEditors();
  void DrawEditorChip(const EditorInfo& info, int index,
                      const ImVec2& chip_size, bool enabled, bool is_recent);
  void DrawProjectDetails();
  void DrawRomSafetyCard();
  void DrawBuildAndCapabilitiesCard();
  void DrawCopyablePathRow(const char* label, const std::string& display_text,
                           const std::string& full_value,
                           const char* id_suffix);

  IEditorSwitcher* editor_switcher_;
  SnapshotProvider snapshot_provider_;
  DashboardActions actions_;
  DashboardSnapshot snapshot_;
  std::string last_identity_key_;
  ProjectWorkflowState last_build_state_ = ProjectWorkflowState::kIdle;
  bool needs_expensive_refresh_ = true;

  gui::PanelWindow window_;
  bool show_ = true;
  bool has_rom_ = false;

  std::vector<EditorInfo> editors_;
  std::vector<EditorType> recent_editors_;
  static constexpr size_t kMaxRecentEditors = 5;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SHELL_WINDOWS_DASHBOARD_PANEL_H_
