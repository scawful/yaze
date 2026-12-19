#ifndef YAZE_APP_EDITOR_MENU_RIGHT_DRAWER_MANAGER_H_
#define YAZE_APP_EDITOR_MENU_RIGHT_DRAWER_MANAGER_H_

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>

#include "absl/types/span.h"
#include "app/editor/editor.h"
#include "app/gui/core/ui_config.h"
#include "imgui/imgui.h"

namespace yaze {

class Rom;

namespace project {
struct YazeProject;
}

namespace core {
class VersionManager;
}

namespace editor {

// Forward declarations
class AgentUiController;
class ProposalDrawer;
class ProposalInboxPanel;
class ToastManager;
class SettingsPanel;
class SelectionPropertiesPanel;
class ProjectManagementPanel;
class ShortcutManager;

/**
 * @class RightDrawerManager
 * @brief Manages right-side sliding drawers for agent chat, proposals, settings
 *
 * Provides a unified drawer system on the right side of the application that:
 * - Slides in/out from the right edge
 * - Shifts the main docking space when expanded
 * - Supports multiple drawer types (agent chat, proposals, settings)
 * - Only one drawer can be active at a time
 *
 * Usage:
 * ```cpp
 * RightDrawerManager drawer_manager;
 * drawer_manager.SetProposalDrawer(&proposal_drawer);
 * drawer_manager.ToggleDrawer(DrawerType::kAgentChat);
 * drawer_manager.Draw();
 * ```
 */
class RightDrawerManager {
 public:
  struct ToolOutputActions {
    std::function<void(const std::string&)> on_open_reference;
    std::function<void(uint32_t)> on_open_address;
    std::function<void(uint32_t)> on_open_lookup;
  };

  enum class DrawerType {
    kNone = 0,
    kAgentChat,
    kProposals,
    kSettings,
    kHelp,
    kNotifications,  // Full notification history panel
    kProperties,     // Legacy/on-demand properties panel (hidden from catalog)
    kProject,        // Project management panel
    kToolOutput      // Tool/query results panel
  };
  using PanelType = DrawerType;

  RightDrawerManager();
  ~RightDrawerManager();

  // Non-copyable
  RightDrawerManager(const RightDrawerManager&) = delete;
  RightDrawerManager& operator=(const RightDrawerManager&) = delete;

  // ============================================================================
  // Configuration
  // ============================================================================

  void SetAgentUiController(AgentUiController* controller) {
    agent_ui_ = controller;
  }
  void SetProposalDrawer(ProposalDrawer* drawer) { proposal_drawer_ = drawer; }
  void SetProposalInboxPanel(ProposalInboxPanel* panel) {
    proposal_inbox_panel_ = panel;
  }
  void SetOpenProposalInboxCallback(std::function<void()> callback) {
    open_proposal_inbox_cb_ = std::move(callback);
  }
  // Proposals have one review list: the Proposal Inbox window. While a
  // redirect is set, opening the retired Proposals drawer calls it instead.
  void SetProposalsRedirect(std::function<void()> redirect) {
    proposals_redirect_ = std::move(redirect);
  }
  void SetSettingsPanel(SettingsPanel* panel) { settings_panel_ = panel; }
  // Supplies a SettingsPanel when the drawer opens with none bound, which
  // happens on the Welcome screen before any session exists. EditorManager
  // creates an empty session, like SwitchToEditor(EditorType::kSettings).
  void SetSettingsPanelProvider(std::function<SettingsPanel*()> provider) {
    settings_panel_provider_ = std::move(provider);
  }
  void SetShortcutManager(ShortcutManager* manager) {
    shortcut_manager_ = manager;
  }
  void SetPropertiesPanel(SelectionPropertiesPanel* panel) {
    properties_panel_ = panel;
  }
  void SetProjectManagementPanel(ProjectManagementPanel* panel) {
    project_panel_ = panel;
  }
  void SetToastManager(ToastManager* manager) { toast_manager_ = manager; }
  void SetRom(Rom* rom) { rom_ = rom; }
  void SetToolOutput(std::string title, std::string query, std::string content,
                     ToolOutputActions actions = {});
  bool SendToolOutputToAgent();
  const std::string& tool_output_title() const { return tool_output_title_; }
  const std::string& tool_output_query() const { return tool_output_query_; }
  const std::string& tool_output_content() const {
    return tool_output_content_;
  }

  /**
   * @brief Set the active editor for context-aware help content
   * @param type The currently active editor type
   */
  void SetActiveEditor(EditorType type) { active_editor_type_ = type; }

  // ============================================================================
  // Panel Control
  // ============================================================================

  /**
   * @brief Toggle a specific drawer on/off
   * @param type Drawer type to toggle
   *
   * If the drawer is already active, it will be closed.
   * If another drawer is active, it will be closed and this one opened.
   */
  void ToggleDrawer(DrawerType type);
  [[deprecated("Use ToggleDrawer() instead.")]]
  void TogglePanel(PanelType type) {
    ToggleDrawer(type);
  }

  /**
   * @brief Open a specific drawer
   * @param type Drawer type to open
   */
  void OpenDrawer(DrawerType type);
  [[deprecated("Use OpenDrawer() instead.")]]
  void OpenPanel(PanelType type) {
    OpenDrawer(type);
  }

  /**
   * @brief Toggle the right sidebar using its last selected persistent tab.
   *
   * Closing the sidebar preserves the selected tab. The first open defaults to
   * Project.
   */
  void ToggleLastDrawer();
  DrawerType GetLastActiveDrawer() const { return last_active_panel_; }

  /**
   * @brief Close the currently active drawer
   */
  void CloseDrawer();
  [[deprecated("Use CloseDrawer() instead.")]]
  void ClosePanel() {
    CloseDrawer();
  }

  /**
   * @brief Cycle to the next/previous right drawer in header order.
   * @param direction Positive for next, negative for previous.
   */
  void CycleDrawer(int direction);
  void CycleToNextDrawer() { CycleDrawer(1); }
  void CycleToPreviousDrawer() { CycleDrawer(-1); }
  [[deprecated("Use CycleDrawer() instead.")]]
  void CyclePanel(int direction) {
    CycleDrawer(direction);
  }

  /**
   * @brief Snap transient animations when host visibility changes.
   *
   * This is used for OS space switches / focus loss so partially animated
   * panel bitmaps do not linger when returning to the app.
   */
  void OnHostVisibilityChanged(bool visible);

  /**
   * @brief Check if any drawer is currently expanded (or animating closed)
   */
  bool IsDrawerExpanded() const;
  [[deprecated("Use IsDrawerExpanded() instead.")]]
  bool IsPanelExpanded() const {
    return IsDrawerExpanded();
  }

  /**
   * @brief Get the currently active drawer type
   */
  DrawerType GetActiveDrawer() const { return active_panel_; }
  [[deprecated("Use GetActiveDrawer() instead.")]]
  PanelType GetActivePanel() const {
    return GetActiveDrawer();
  }

  /**
   * @brief Check if a specific drawer is active
   */
  bool IsDrawerActive(DrawerType type) const { return active_panel_ == type; }
  [[deprecated("Use IsDrawerActive() instead.")]]
  bool IsPanelActive(PanelType type) const {
    return IsDrawerActive(type);
  }

  // ============================================================================
  // Dimensions
  // ============================================================================

  /** Current animated width used by layout and rendering. */
  float GetDrawerWidth() const;
  /** Full responsive width used to make stable overlay decisions. */
  float GetExpandedDrawerWidth() const;
  /** Current normalized open progress in [0, 1]. */
  float GetAnimationProgress() const { return panel_animation_; }
  /** Current spring animation velocity (progress units per second). */
  float GetAnimationVelocity() const;
  /** True while the drawer open/close spring animation is in flight. */
  bool IsAnimating() const { return animating_; }
  [[deprecated("Use GetDrawerWidth() instead.")]]
  float GetPanelWidth() const {
    return GetDrawerWidth();
  }

  /**
   * @brief Get the width of the collapsed panel strip (toggle buttons)
   */
  static constexpr float GetCollapsedWidth() { return 0.0f; }

  /**
   * @brief Set drawer width for a specific drawer type
   */
  void SetDrawerWidth(DrawerType type, float width);
  [[deprecated("Use SetDrawerWidth() instead.")]]
  void SetPanelWidth(PanelType type, float width) {
    SetDrawerWidth(type, width);
  }

  /**
   * @brief Reset all drawer widths to their defaults
   */
  void ResetDrawerWidths();

  /**
   * @brief Get the default width for a specific drawer type
   * @param type The drawer type
   * @param editor The optional editor type for context-aware sizing
   * @return Default width in logical pixels
   */
  static float GetDefaultDrawerWidth(DrawerType type,
                                     EditorType editor = EditorType::kUnknown);

  struct PanelSizeLimits {
    float min_width = 280.0f;
    float max_width_ratio = gui::UIConfig::kMaxPanelWidthRatio;
  };

  /**
   * @brief Set sizing constraints for an individual right panel.
   */
  void SetPanelSizeLimits(PanelType type, const PanelSizeLimits& limits);
  PanelSizeLimits GetPanelSizeLimits(PanelType type) const;
  void SetDrawerSizeLimits(DrawerType type, const PanelSizeLimits& limits) {
    SetPanelSizeLimits(type, limits);
  }
  PanelSizeLimits GetDrawerSizeLimits(DrawerType type) const {
    return GetPanelSizeLimits(type);
  }
  float GetClampedPanelWidth(PanelType type, float viewport_width) const;

  /** Persist one shared width and migrate legacy per-drawer width maps. */
  std::unordered_map<std::string, float> SerializeDrawerWidths() const;
  void RestoreDrawerWidths(
      const std::unordered_map<std::string, float>& widths);

  void SetDrawerWidthChangedCallback(
      std::function<void(DrawerType, float)> callback) {
    on_panel_width_changed_ = std::move(callback);
  }

  // ============================================================================
  // Rendering
  // ============================================================================

  /**
   * @brief Draw the drawer and its contents
   *
   * Should be called after the main docking space is drawn.
   * The drawer will position itself on the right edge.
   */
  void Draw();

  /** Draw one right-sidebar toggle that restores the last selected tab. */
  bool DrawSidebarToggleButton();
  [[deprecated("Use DrawSidebarToggleButton() instead.")]]
  bool DrawDrawerToggleButtons() {
    return DrawSidebarToggleButton();
  }

  /** Menu-bar width reserved for the right-sidebar toggle. */
  static float GetSidebarToggleWidth();
  [[deprecated("Use GetSidebarToggleWidth() instead.")]]
  static float GetDrawerToggleClusterWidth() {
    return GetSidebarToggleWidth();
  }

  // ============================================================================
  // Panel-specific accessors
  // ============================================================================

  ProposalDrawer* proposal_drawer() const { return proposal_drawer_; }
  SettingsPanel* settings_panel() const { return settings_panel_; }
  SelectionPropertiesPanel* properties_panel() const {
    return properties_panel_;
  }
  ProjectManagementPanel* project_panel() const { return project_panel_; }

 private:
  friend class RightDrawerManagerTestPeer;

  void DrawPanelHeader(PanelType type, const char* title, const char* icon);
  void DrawDrawerNavStrip(PanelType current_panel);
  void DrawHeaderActions(PanelType type);
  void DrawHeaderContextBadge(PanelType type, float available_width);
  void DrawAgentChatPanel();
  void DrawProposalsPanel();
  void DrawSettingsPanel();
  void DrawHelpPanel();
  void DrawNotificationsPanel();
  void DrawPropertiesPanel();
  void DrawProjectPanel();
  void DrawToolOutputPanel();
  bool DrawAgentQuickActions();

  // Help panel helpers for context-aware content
  void DrawEditorContextHeader();
  void DrawGlobalShortcuts();
  void DrawEditorSpecificShortcuts();
  void DrawEditorSpecificHelp();
  void DrawQuickActionButtons();
  void DrawAboutSection();

  // Styling helpers for consistent panel UI
  bool BeginPanelSection(const char* label, const char* icon = nullptr,
                         bool default_open = true);
  void EndPanelSection();
  void DrawPanelDivider();
  void DrawPanelLabel(const char* label);
  void DrawPanelValue(const char* label, const char* value);
  void DrawPanelDescription(const char* text);
  std::string GetShortcutLabel(const std::string& action,
                               const std::string& fallback) const;
  void DrawShortcutRow(const std::string& action, const char* description,
                       const std::string& fallback);
  float GetConfiguredPanelWidth(PanelType type) const;
  float GetClampedPanelWidthForValue(PanelType type, float viewport_width,
                                     float width) const;
  PanelSizeLimits GetSharedPanelSizeLimits() const;
  void NotifyPanelWidthChanged(PanelType type, float width);
  void SeedDrawerSpringIfNeeded();
  void ResetDrawerSpring();
  static std::string PanelTypeKey(PanelType type);

  // Active and last-selected persistent tab.
  PanelType active_panel_ = PanelType::kNone;
  PanelType last_active_panel_ = PanelType::kProject;

  // Active editor for context-aware help
  EditorType active_editor_type_ = EditorType::kUnknown;

  // Every drawer uses the same user-resizable width so switching tabs does not
  // move the workspace edge.
  float shared_width_ = 480.0f;

  // Component references (not owned)
  AgentUiController* agent_ui_ = nullptr;
  ProposalDrawer* proposal_drawer_ = nullptr;
  ProposalInboxPanel* proposal_inbox_panel_ = nullptr;
  std::function<void()> open_proposal_inbox_cb_;
  std::function<void()> proposals_redirect_;
  SettingsPanel* settings_panel_ = nullptr;
  std::function<SettingsPanel*()> settings_panel_provider_;
  ShortcutManager* shortcut_manager_ = nullptr;
  SelectionPropertiesPanel* properties_panel_ = nullptr;
  ProjectManagementPanel* project_panel_ = nullptr;
  ToastManager* toast_manager_ = nullptr;
  Rom* rom_ = nullptr;
  std::string tool_output_title_;
  std::string tool_output_query_;
  std::string tool_output_content_;
  ToolOutputActions tool_output_actions_;

  // Properties panel lock state
  bool properties_locked_ = false;

  // Animation state
  std::string animator_key_;
  bool spring_seeded_ = false;
  float panel_animation_ = 0.0f;   // 0.0 = fully closed, 1.0 = fully open
  float animation_target_ = 0.0f;  // Target value for spring animation
  bool animating_ = false;
  bool closing_ = false;                        // True during close animation
  PanelType closing_panel_ = PanelType::kNone;  // Panel being animated closed
  std::unordered_map<std::string, PanelSizeLimits> panel_size_limits_;
  std::function<void(PanelType, float)> on_panel_width_changed_;
};

/**
 * @brief Get the name of a panel type
 */
const char* GetPanelTypeName(RightDrawerManager::PanelType type);

/**
 * @brief Get the icon for a panel type
 */
const char* GetPanelTypeIcon(RightDrawerManager::PanelType type);

/**
 * @brief Shortcut action id used by ShortcutManager for a drawer toggle.
 */
const char* GetPanelShortcutAction(RightDrawerManager::PanelType type);

/**
 * @brief One entry in the shared right-drawer catalog (header / overflow / View).
 */
struct DrawerCatalogEntry {
  RightDrawerManager::DrawerType type;
  const char* name = nullptr;
  const char* icon = nullptr;
  const char* shortcut_action = nullptr;
};

/**
 * @brief Switchable drawers in header-cycle order (excludes Tool Output).
 */
absl::Span<const DrawerCatalogEntry> GetDrawerCatalog();

inline const char* GetDrawerTypeName(RightDrawerManager::DrawerType type) {
  return GetPanelTypeName(type);
}

inline const char* GetDrawerTypeIcon(RightDrawerManager::DrawerType type) {
  return GetPanelTypeIcon(type);
}

inline const char* GetDrawerShortcutAction(
    RightDrawerManager::DrawerType type) {
  return GetPanelShortcutAction(type);
}

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_MENU_RIGHT_DRAWER_MANAGER_H_
