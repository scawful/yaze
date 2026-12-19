#ifndef YAZE_APP_EDITOR_MENU_STATUS_BAR_H_
#define YAZE_APP_EDITOR_MENU_STATUS_BAR_H_

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/editor/core/editor_context.h"
#include "app/editor/events/ui_events.h"
#include "app/editor/system/project_workflow_status.h"

namespace yaze {

class Rom;

namespace editor {

/**
 * @brief Optional behavior for an interactive status bar segment.
 *
 * Any segment setter that accepts this struct renders the text with a hand
 * cursor on hover, invokes @ref on_click when the segment is clicked, and
 * shows @ref tooltip as a hover tooltip. All fields are optional; a default-
 * constructed instance renders as plain display-only text.
 */
struct StatusBarSegmentOptions {
  std::function<void()> on_click;
  std::string tooltip;
  // Optional display override for segments with a formatted default (e.g.
  // "Fit (156%)" for the zoom segment).
  std::string label_override;
};

/**
 * @brief Data and callbacks powering the always-available Root Workspace Switcher.
 *
 * Shared by the StatusBar button and the floating corner fallback pill when
 * both the Activity Bar and StatusBar are hidden.
 */
struct RootWorkspaceSwitcherConfig {
  std::vector<std::string> categories;
  std::string active_category;
  std::string active_editor_label;
  bool has_rom = false;
  bool dungeon_available = false;
  bool dungeon_workbench_mode = false;
  bool sidebar_visible = true;
  bool proposal_inbox_available = false;
  int proposal_inbox_count = -1;
  bool proposal_workbench_available = false;
  bool proposal_workbench_open = false;
  bool has_project = false;

  std::function<void(const std::string& category)> on_select_category;
  std::function<void(bool workbench_mode)> on_set_dungeon_workflow_mode;
  std::function<bool(const std::string& window_id)> is_window_open;
  std::function<void(const std::string& window_id)> on_toggle_window;
  std::function<void()> on_open_proposals_inbox;
  std::function<void()> on_toggle_proposal_workbench;
  std::function<void()> on_toggle_activity_bar;
  std::function<void()> on_open_window_browser;
  std::function<void()> on_open_project_dashboard;
  std::function<void()> on_open_rom_library;
  std::function<void()> on_build_project;
  std::function<void()> on_run_project;
  std::function<void()> on_open_session_switcher;
  std::function<void()> on_open_command_palette;
};

/**
 * @class StatusBar
 * @brief A session-aware status bar displayed at the bottom of the application
 *
 * The StatusBar sits outside the ImGui dockspace (like the sidebars) and displays:
 * - ROM filename and dirty status indicator
 * - Session number / display name (when multiple ROMs open)
 * - Active editor (context strip; clickable to switch)
 * - Dirty-scope summary (ROM / Project / Rooms / …)
 * - Cursor position (context-aware based on active editor)
 * - Selection info (count, dimensions)
 * - Zoom level
 * - Current editor mode/tool
 * - Custom segments from editors (Room, Map, Drawer, …)
 *
 * Each editor can update its relevant segments by calling the Set* methods or 
 * publishing StatusUpdateEvents to the event bus.
 *
 * Usage:
 * ```cpp
 * status_bar_.Initialize(&editor_context);
 * // ... 
 * editor_context.GetEventBus().Publish(StatusUpdateEvent::Cursor(x, y));
 * ```
 */
class StatusBar {
 public:
  StatusBar();
  ~StatusBar();
  StatusBar(const StatusBar&) = delete;
  StatusBar& operator=(const StatusBar&) = delete;

  void Initialize(GlobalEditorContext* context);

  // ============================================================================
  // Configuration
  // ============================================================================

  /**
   * @brief Enable or disable the status bar
   */
  void SetEnabled(bool enabled) { enabled_ = enabled; }
  bool IsEnabled() const { return enabled_; }

  /**
   * @brief Set the current ROM for dirty status and filename display
   */
  void SetRom(Rom* rom) { rom_ = rom; }

  /**
   * @brief Set session information
   * @param session_id Current session index (0-based)
   * @param total_sessions Total number of open sessions
   * @param display_name Optional friendly name (shown when total_sessions > 1)
   */
  void SetSessionInfo(size_t session_id, size_t total_sessions,
                      const std::string& display_name = {});

  /**
   * @brief Set the active editor category/name for the context strip.
   *
   * Shown between session and location/cursor segments. Optional click opens
   * the editor switcher (Ctrl+E).
   */
  void SetActiveEditor(const std::string& name);
  void SetActiveEditor(const std::string& name,
                       StatusBarSegmentOptions options);
  void ClearActiveEditor();

  /**
   * @brief Compact dirty-scope chip (ROM / Project / Rooms / …).
   *
   * Complements the ROM filename dirty dot with an explicit scope summary.
   */
  void SetDirtyScope(const std::string& short_label);
  void SetDirtyScope(const std::string& short_label,
                     StatusBarSegmentOptions options);
  void ClearDirtyScope();

  // Persistent status-bar notification (for cancelled project opens / save
  // refusals). Not cleared by ClearEditorContributions().
  void SetNotification(const std::string& message);
  void SetNotification(const std::string& message,
                       StatusBarSegmentOptions options);
  void ClearNotification();

  // Test / introspection helpers (display state only).
  const std::string& active_editor_for_test() const { return active_editor_; }
  bool has_active_editor_for_test() const { return has_active_editor_; }
  const std::string& dirty_scope_for_test() const { return dirty_scope_; }
  bool has_dirty_scope_for_test() const { return has_dirty_scope_; }
  const std::string& notification_for_test() const { return notification_; }
  bool has_notification_for_test() const { return has_notification_; }
  const std::string& session_display_name_for_test() const {
    return session_display_name_;
  }

  // ============================================================================
  // Context Setters (called by active editor)
  // ============================================================================

  /**
   * @brief Set cursor/mouse position in editor coordinates
   * @param x X coordinate (tile, pixel, or editor-specific)
   * @param y Y coordinate (tile, pixel, or editor-specific)
   * @param label Optional label (e.g., "Tile", "Pos", "Map")
   */
  void SetCursorPosition(int x, int y, const char* label = "Pos");
  void SetCursorPosition(int x, int y, const char* label,
                         StatusBarSegmentOptions options);

  /**
   * @brief Clear cursor position (no cursor in editor)
   */
  void ClearCursorPosition();

  /**
   * @brief Set selection information
   * @param count Number of selected items
   * @param width Width of selection (optional, 0 to hide)
   * @param height Height of selection (optional, 0 to hide)
   */
  void SetSelection(int count, int width = 0, int height = 0);

  /**
   * @brief Clear selection info
   */
  void ClearSelection();

  /**
   * @brief Set current zoom level
   * @param level Zoom multiplier (e.g., 1.0, 2.0, 0.5)
   */
  void SetZoom(float level);
  void SetZoom(float level, StatusBarSegmentOptions options);

  /**
   * @brief Clear zoom display
   */
  void ClearZoom();

  /**
   * @brief Set the current editor mode or tool
   * @param mode Mode string (e.g., "Draw", "Select", "Entity")
   */
  void SetEditorMode(const std::string& mode);
  void SetEditorMode(const std::string& mode, StatusBarSegmentOptions options);

  /**
   * @brief Clear editor mode display
   */
  void ClearEditorMode();

  /**
   * @brief Set a custom segment with key-value pair
   * @param key Segment identifier
   * @param value Value to display
   */
  void SetCustomSegment(const std::string& key, const std::string& value);
  void SetCustomSegment(const std::string& key, const std::string& value,
                        StatusBarSegmentOptions options);

  /**
   * @brief Remove a custom segment
   */
  void ClearCustomSegment(const std::string& key);

  /**
   * @brief Clear all context (cursor, selection, zoom, mode, custom)
   */
  void ClearAllContext();

  /**
   * @brief Clear frame-scoped editor contributions.
   *
   * Use this before calling Editor::ContributeStatus() each frame. It resets
   * mode/custom segments without wiping event-driven cursor, selection, or
   * zoom state that may still be owned by older editors.
   */
  void ClearEditorContributions();

  // ============================================================================
  // Agent Status
  // ============================================================================

  void SetAgentInfo(const std::string& provider, const std::string& model,
                    bool active);
  void ClearAgentInfo();
  void SetBuildStatus(const ProjectWorkflowStatus& status) {
    build_status_ = status;
  }
  void SetRunStatus(const ProjectWorkflowStatus& status) {
    run_status_ = status;
  }
  void ClearProjectWorkflowStatus() {
    build_status_ = ProjectWorkflowStatus{};
    run_status_ = ProjectWorkflowStatus{};
  }
  void SetAgentToggleCallback(std::function<void()> callback) {
    agent_toggle_callback_ = std::move(callback);
  }

  // ============================================================================
  // Rendering
  // ============================================================================

  /**
   * @brief Draw the status bar
   *
   * Should be called each frame. The status bar positions itself at the
   * bottom of the viewport, outside the dockspace.
   */
  void Draw();
  void SetProposalInboxAction(StatusBarSegmentOptions action) {
    proposal_inbox_action_ = std::move(action);
  }
  void SetProposalInboxCount(int count) { proposal_inbox_count_ = count; }
  int proposal_inbox_count_for_test() const { return proposal_inbox_count_; }

  // ============================================================================
  // Root Workspace Switcher & UI Annotation Hooks
  // ============================================================================

  static constexpr const char* kRootWorkspaceSwitcherPopupId =
      "##RootWorkspaceSwitcherPopup";

  void SetRootWorkspaceSwitcher(RootWorkspaceSwitcherConfig config);
  const RootWorkspaceSwitcherConfig& root_workspace_switcher() const {
    return root_switcher_;
  }
  static bool IsCategoryRomRequired(const std::string& category);
  static std::string BuildRootSwitcherButtonLabel(
      const RootWorkspaceSwitcherConfig& config);
  static void PrepareRootWorkspaceSwitcherPopupPosition(float anchor_min_x,
                                                        float anchor_min_y,
                                                        float anchor_max_x,
                                                        float anchor_max_y);
  static void DrawRootWorkspaceSwitcherPopup(
      const RootWorkspaceSwitcherConfig& config);

  void SetUiAnnotateCallback(std::function<void()> callback);
  void SetUiAnnotateState(bool active, int saved_count);
  bool ui_annotate_active_for_test() const { return ui_annotate_active_; }
  int ui_annotate_saved_count_for_test() const {
    return ui_annotate_saved_count_;
  }
  bool has_ui_annotate_callback_for_test() const {
    return static_cast<bool>(ui_annotate_callback_);
  }

  /**
   * @brief Get the height of the status bar
   * @return Height in pixels (0 if disabled)
   */
  float GetHeight() const;
  static float GetScaledHeight();

  static constexpr float kStatusBarHeight = 24.0f;
  static constexpr float kStatusBarTouchHeight = 44.0f;

  // Build identity chip and "This build" popover controls (useful in tests).
  void SetBuildIdentityOverrides(const std::string& executable_path,
                                 const std::string& build_info_path,
                                 const std::string& changes_path,
                                 const std::string& env_channel = "");
  void OpenThisBuildPopover() { request_this_build_popover_ = true; }
  // The build-identity chip is on by default; fixtures that probe the layout of
  // the context chips can hide it.
  void SetBuildIdentityChipVisible(bool visible) { show_build_chip_ = visible; }
  bool IsThisBuildPopoverOpen() const { return this_build_popover_open_; }
  std::string BuildIdentityChipText();
  std::string BuildIdentitySummaryText();

 private:
  struct ThisBuildState;

  void HandleStatusUpdate(const StatusUpdateEvent& event);

  ThisBuildState& EnsureBuildState();
  void EnsureBuildIdentityLoaded();
  void RefreshBuildChangelog();
  void DrawRootWorkspaceSwitcherSegment(float button_pad_x, float button_pad_y);
  void DrawRomSegment();
  void DrawSessionSegment();
  void DrawActiveEditorSegment();
  void DrawDirtyScopeSegment();
  void DrawNotificationSegment();
  void DrawCursorSegment();
  void DrawSelectionSegment();
  void DrawZoomSegment();
  void DrawModeSegment();
  void DrawAgentSegment(float button_pad_x, float button_pad_y);
  void DrawUiAnnotateSegment(float button_pad_x, float button_pad_y);
  void DrawBuildIdentityChip(float button_pad_x, float button_pad_y);
  void DrawThisBuildPopover(float anchor_min_x, float anchor_min_y,
                            float anchor_max_x, float anchor_max_y);
  void DrawProjectWorkflowSegment(const ProjectWorkflowStatus& status,
                                  const char* default_icon);
  void DrawCustomSegments();
  void DrawSeparator();

  GlobalEditorContext* context_ = nullptr;
  bool enabled_ = false;
  Rom* rom_ = nullptr;

  // Session info
  size_t session_id_ = 0;
  size_t total_sessions_ = 1;
  std::string session_display_name_;

  // Active editor (manager-owned context strip)
  bool has_active_editor_ = false;
  std::string active_editor_;
  StatusBarSegmentOptions active_editor_options_;

  // Dirty scope summary (manager-owned)
  bool has_dirty_scope_ = false;
  std::string dirty_scope_;
  StatusBarSegmentOptions dirty_scope_options_;

  // Manager-owned persistent notification (survives ClearEditorContributions)
  int proposal_inbox_count_ = -1;
  StatusBarSegmentOptions proposal_inbox_action_;
  bool has_notification_ = false;
  std::string notification_;
  StatusBarSegmentOptions notification_options_;

  // Cursor position
  bool has_cursor_ = false;
  int cursor_x_ = 0;
  int cursor_y_ = 0;
  std::string cursor_label_ = "Pos";
  StatusBarSegmentOptions cursor_options_;

  // Selection
  bool has_selection_ = false;
  int selection_count_ = 0;
  int selection_width_ = 0;
  int selection_height_ = 0;

  // Zoom
  bool has_zoom_ = false;
  float zoom_level_ = 1.0f;
  StatusBarSegmentOptions zoom_options_;

  // Editor mode
  bool has_mode_ = false;
  std::string editor_mode_;
  StatusBarSegmentOptions mode_options_;

  // Custom segments — vector preserves insertion order for stable rendering.
  struct CustomSegment {
    std::string key;
    std::string value;
    StatusBarSegmentOptions options;
  };
  std::vector<CustomSegment> custom_segments_;

  // Agent status
  bool has_agent_ = false;
  bool agent_active_ = false;
  std::string agent_provider_;
  std::string agent_model_;
  std::function<void()> agent_toggle_callback_;

  // Root workspace switcher & UI area annotation hook
  RootWorkspaceSwitcherConfig root_switcher_;
  std::function<void()> ui_annotate_callback_;
  bool ui_annotate_active_ = false;
  int ui_annotate_saved_count_ = 0;

  ProjectWorkflowStatus build_status_;
  ProjectWorkflowStatus run_status_;

  // Build identity chip & "This build" popover state (pimpl keeps build
  // identity headers private to status_bar.cc).
  std::unique_ptr<ThisBuildState> this_build_;
  bool request_this_build_popover_ = false;
  bool show_build_chip_ = true;
  bool this_build_popover_open_ = false;
  float this_build_chip_min_x_ = 0.0f;
  float this_build_chip_min_y_ = 0.0f;
  float this_build_chip_max_x_ = 0.0f;
  float this_build_chip_max_y_ = 0.0f;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_MENU_STATUS_BAR_H_
