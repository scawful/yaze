#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include "app/application.h"
#include "app/editor/agent/agent_ui_controller.h"
#ifdef YAZE_BUILD_AGENT_UI
#include "app/editor/agent/ui/review_boards/review_boards_view.h"
#endif
#include "app/editor/core/content_registry.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/layout/window_delegate.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/palette/palette_utility.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/coordinator/welcome_screen.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/shell/windows/project_management_panel.h"
#include "app/editor/system/command_palette_providers.h"
#include "app/editor/system/commands/command_palette_goto.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/session/project_manager.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "app/editor/system/workspace/panel_host.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/background_renderer.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/file_util.h"
#include "util/platform_paths.h"
#include "util/ui_thread_queue.h"

namespace yaze {
namespace editor {

UICoordinator::UICoordinator(
    EditorManager* editor_manager, RomFileManager& rom_manager,
    ProjectManager& project_manager, EditorRegistry& editor_registry,
    WorkspaceWindowManager& window_manager,
    SessionCoordinator& session_coordinator, WindowDelegate& window_delegate,
    ToastManager& toast_manager, PopupManager& popup_manager,
    ShortcutManager& shortcut_manager)
    : editor_manager_(editor_manager),
      rom_manager_(rom_manager),
      project_manager_(project_manager),
      editor_registry_(editor_registry),
      window_manager_(window_manager),
      session_coordinator_(session_coordinator),
      window_delegate_(window_delegate),
      toast_manager_(toast_manager),
      popup_manager_(popup_manager),
      shortcut_manager_(shortcut_manager),
      ui_friction_reporter_(editor_manager, toast_manager) {
#ifdef YAZE_WITH_GRPC
  // Resolve the controller per capture: it owns this coordinator, so it is
  // not registered with Application yet while this constructor runs.
  ui_friction_reporter_.SetScreenshotRequester(
      [](const std::string& path, UiFrictionReporter::ScreenshotCallback done) {
        Controller* controller = Application::Instance().GetController();
        if (controller == nullptr) {
          done(absl::FailedPreconditionError("No main window to capture."));
          return;
        }
        controller->RequestScreenshot(
            {.preferred_path = path,
             .format = test::ScreenshotFormat::kPng,
             .reveal_to_user = false,
             .callback =
                 [done = std::move(done)](
                     absl::StatusOr<test::ScreenshotArtifact> artifact) {
                   if (!artifact.ok()) {
                     done(artifact.status());
                     return;
                   }
                   done(artifact->file_path);
                 }});
      });
#endif
  // Initialize welcome screen with proper callbacks
  welcome_screen_ = std::make_unique<WelcomeScreen>();

  // Bind persistent prefs so animation tweaks survive restart.
  if (editor_manager_) {
    welcome_screen_->SetUserSettings(&editor_manager_->user_settings());
  }

  // Wire welcome screen callbacks to EditorManager
  welcome_screen_->SetOpenRomCallback([this]() {
#ifdef __EMSCRIPTEN__
    // In web builds, trigger the file input element directly
    // The file input handler in app.js will handle the file selection
    // and call LoadRomFromWeb, which will update the ROM
    EM_ASM({
      var romInput = document.getElementById('rom-input');
      if (romInput) {
        romInput.click();
      }
    });
    // Don't hide welcome screen yet - it will be hidden when ROM loads
    // (DrawWelcomeScreen auto-transitions to Dashboard on ROM load)
#else
    if (editor_manager_) {
      auto status = editor_manager_->LoadRom();
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to load ROM: %s", status.message()),
            ToastType::kError);
      }
#if !(defined(__APPLE__) && TARGET_OS_IOS == 1)
      else {
        // Transition to Dashboard on successful ROM load
        SetStartupSurface(StartupSurface::kDashboard);
      }
#endif
    }
#endif
  });

  welcome_screen_->SetNewProjectCallback(
      [this]() { new_project_dialog_.Open("Vanilla ROM Hack"); });

  new_project_dialog_.SetCreateCallback(
      [this](const std::string& template_name, const std::string& rom_path,
             const std::string& project_name) -> absl::Status {
        if (!editor_manager_) {
          return absl::FailedPreconditionError(
              "Editor manager is not available");
        }
        const bool dashboard_was_visible = show_editor_selection_;
        const auto first_notice = toast_manager_.pending_count();
        auto status = editor_manager_->CreateNewProjectFromRom(
            template_name, rom_path, project_name);
        toast_manager_.DismissProgressSuccessesSince(first_notice);
        if (!status.ok()) {
          // A provisional ROM can open the dashboard before validation fails.
          // Leave the original surface behind the wizard for retry or cancel.
          show_editor_selection_ = dashboard_was_visible;
          return status;
        }
        toast_manager_.Show(
            absl::StrFormat("Created project “%s”", project_name),
            ToastType::kSuccess);
        SetStartupSurface(StartupSurface::kDashboard);
        return absl::OkStatus();
      });

  welcome_screen_->SetOpenProjectCallback([this](const std::string& filepath) {
    if (editor_manager_) {
      auto status = editor_manager_->OpenRomOrProject(filepath);
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to open project: %s", status.message()),
            ToastType::kError);
      } else if (!editor_manager_->has_pending_project_open_attention()) {
        // Transition to Dashboard on successful project open
        SetStartupSurface(StartupSurface::kDashboard);
      }
    }
  });

  welcome_screen_->SetOpenProjectManagementCallback([this]() {
    if (editor_manager_) {
      editor_manager_->ShowProjectManagement();
      SetStartupSurface(StartupSurface::kDashboard);
    }
  });

  welcome_screen_->SetComingFromZScreamCallback([this]() {
    popup_manager_.Show(PopupID::kComingFromZScream);
    if (editor_manager_) {
      editor_manager_->feature_hint_manager()->Dismiss(
          FeatureHintId::kZScreamWelcome);
    }
  });

  welcome_screen_->SetOpenPrototypeResearchCallback([this]() {
    if (!editor_manager_) {
      return;
    }
    editor_manager_->SwitchToEditor(EditorType::kGraphics, true);
    window_manager_.OpenWindow("graphics.prototype_viewer");
    SetWelcomeScreenVisible(false);
    SetWelcomeScreenManuallyClosed(true);
  });

  welcome_screen_->SetOpenAssemblyEditorNoRomCallback([this]() {
    if (!editor_manager_) {
      return;
    }
    editor_manager_->SwitchToEditor(EditorType::kAssembly, true);
    window_manager_.OpenWindow("assembly.code_editor");
    SetWelcomeScreenVisible(false);
    SetWelcomeScreenManuallyClosed(true);
  });
}

void UICoordinator::SetWelcomeScreenBehavior(StartupVisibility mode) {
  welcome_behavior_override_ = mode;
  if (mode == StartupVisibility::kHide) {
    welcome_screen_manually_closed_ = true;
    // If hiding welcome, transition to appropriate state
    if (current_startup_surface_ == StartupSurface::kWelcome) {
      SetStartupSurface(StartupSurface::kDashboard);
    }
  } else if (mode == StartupVisibility::kShow) {
    welcome_screen_manually_closed_ = false;
    SetStartupSurface(StartupSurface::kWelcome);
  }
}

void UICoordinator::SetDashboardBehavior(StartupVisibility mode) {
  if (dashboard_behavior_override_ == mode) {
    return;
  }
  dashboard_behavior_override_ = mode;
  if (mode == StartupVisibility::kShow) {
    // Only transition to dashboard if we're not in welcome
    if (current_startup_surface_ != StartupSurface::kWelcome) {
      SetStartupSurface(StartupSurface::kDashboard);
    }
  } else if (mode == StartupVisibility::kHide) {
    // If hiding dashboard, transition to editor state
    if (current_startup_surface_ == StartupSurface::kDashboard) {
      SetStartupSurface(StartupSurface::kEditor);
    }
  }
}

void UICoordinator::DrawBackground() {
  if (!ImGui::GetCurrentContext()) {
    return;
  }

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (!viewport) {
    return;
  }

  ImDrawList* bg_draw_list =
      ImGui::GetBackgroundDrawList(const_cast<ImGuiViewport*>(viewport));

  auto& theme_manager = gui::ThemeManager::Get();
  auto current_theme = theme_manager.GetCurrentTheme();
  auto& bg_renderer = gui::BackgroundRenderer::Get();

  // Draw grid covering the entire main viewport
  ImVec2 grid_pos = viewport->WorkPos;
  ImVec2 grid_size = viewport->WorkSize;
  bg_renderer.RenderDockingBackground(bg_draw_list, grid_pos, grid_size,
                                      current_theme.primary);
}

void UICoordinator::DrawAllUI() {
  // Note: Theme styling is applied by ThemeManager, not here
  // This is called from EditorManager::Update() - don't call menu bar stuff
  // here

  // Draw UI windows and dialogs
  // Session dialogs are drawn by SessionCoordinator separately to avoid
  // duplication
  DrawCommandPalette();          // Ctrl+Shift+P (+ Window Finder seeds window:)
  DrawPanelFinder();             // Legacy modal (kept for direct flag use)
  DrawShortcutsBrowser();        // Help > Keyboard Shortcuts
  DrawGlobalSearch();            // Ctrl+Shift+K
  DrawWorkspacePresetDialogs();  // Save/Load workspace dialogs
  DrawLayoutPresets();           // Layout preset dialogs
  DrawWelcomeScreen();           // Welcome screen
  DrawProjectHelp();             // Project help
  DrawWindowManagementUI();      // Window management

#ifdef YAZE_BUILD_AGENT_UI
  if (show_ai_agent_) {
    if (editor_manager_) {
      editor_manager_->ShowAIAgent();
    }
    show_ai_agent_ = false;
  }

  if (show_chat_history_) {
    if (editor_manager_) {
      editor_manager_->ShowChatHistory();
    }
    show_chat_history_ = false;
  }

  if (show_proposal_drawer_) {
    if (editor_manager_) {
      if (auto* right_panel = editor_manager_->right_drawer_manager()) {
        right_panel->OpenDrawer(RightDrawerManager::DrawerType::kProposals);
      }
    }
    show_proposal_drawer_ = false;
  }
#endif

  ui_friction_reporter_.Draw();  // Ctrl+Shift+J (Help: Report UI Friction)

  // Draw popups and toasts
  DrawAllPopups();
  toast_manager_.Draw();
}

bool UICoordinator::IsCompactLayout() const {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (!viewport) {
    return false;
  }
  const float font_size =
      ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f
          ? ImGui::GetFontSize()
          : 13.0f;
  return gui::ResolveActiveViewportLayoutState(viewport->WorkSize, font_size)
      .IsCompact();
}

// =============================================================================
// Menu Bar Helpers
// =============================================================================

bool UICoordinator::DrawMenuBarIconButton(const char* icon, const char* tooltip,
                                          bool is_active) {
  // Consistent button styling: transparent background, themed text
  gui::StyleColorGuard btn_guard(
      {{ImGuiCol_Button,
        gui::ThemeManager::Get().GetCurrentTheme().button.WithAlpha(0.0f)},
       {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighVec4()},
       {ImGuiCol_ButtonActive, gui::GetSurfaceContainerHighestVec4()},
       {ImGuiCol_Text,
        is_active ? gui::GetPrimaryVec4() : gui::GetTextSecondaryVec4()}});

  bool clicked = ImGui::SmallButton(icon);

  if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    ImGui::SetTooltip("%s", tooltip);
  }

  return clicked;
}

float UICoordinator::GetMenuBarIconButtonWidth() {
  // SmallButton width = text width + frame padding * 2
  const float frame_padding = ImGui::GetStyle().FramePadding.x;
  // Use a standard icon width (Material Design icons are uniform)
  const float icon_width = ImGui::CalcTextSize(ICON_MD_SETTINGS).x;
  return icon_width + frame_padding * 2.0f;
}

void UICoordinator::DrawMenuBarExtras() {
  // Right-aligned status cluster: dirty indicator, session, appearance, bell.
  // The sidebar toggle uses screen coordinates so it stays fixed when the
  // dockspace resizes due to sidebar open/close.
  auto* current_rom = editor_manager_->GetCurrentRom();

  const float item_spacing = gui::ScaledPx(6.0f);
  const float padding = gui::ScaledPx(8.0f);

  auto CalcSmallButtonWidth = [](const char* label) -> float {
    // SmallButton width = text width + frame padding * 2
    const float frame_padding = ImGui::GetStyle().FramePadding.x;
    const float text_w = ImGui::CalcTextSize(label).x;
    return text_w + frame_padding * 2.0f;
  };

  // Get TRUE viewport dimensions (not affected by dockspace resize)
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const float true_viewport_right = viewport->WorkPos.x + viewport->WorkSize.x;

  const bool has_panel_toggles =
      editor_manager_->right_drawer_manager() != nullptr;
  float panel_buttons_width = 0.0f;
  if (has_panel_toggles) {
    panel_buttons_width = RightDrawerManager::GetSidebarToggleWidth();
  }

  // Reserve only the real button footprint so compact icon toggles do not
  // leave a dead gap before the right edge cluster.
  float panel_region_width = panel_buttons_width;
#ifdef __EMSCRIPTEN__
  // WASM hide menu bar toggle (drawn inline after panel buttons).
  panel_region_width +=
      CalcSmallButtonWidth(ICON_MD_EXPAND_LESS) + item_spacing;
#endif

  // Calculate screen X position for panel toggles (fixed at the dockspace right
  // edge; never subtract an overlay drawer's width).
  const float menu_items_end = ImGui::GetCursorPosX() + gui::ScaledPx(12.0f);
  const float window_width = ImGui::GetWindowWidth();
  const float window_screen_x = ImGui::GetWindowPos().x;
  const float docked_right_offset = editor_manager_->GetRightLayoutOffset();
  float panel_screen_x =
      true_viewport_right - docked_right_offset - panel_region_width;
  panel_screen_x = std::max(panel_screen_x, window_screen_x + menu_items_end);

  // Convert panel screen X to window-local coordinates for space calculation
  float panel_local_x = panel_screen_x - window_screen_x;
  float region_end =
      std::max(menu_items_end,
               std::min(window_width - padding, panel_local_x - item_spacing));

  // Progressive show/hide when space is tight
  bool has_dirty_rom =
      current_rom && current_rom->is_loaded() && current_rom->dirty();
  bool has_multiple_sessions = session_coordinator_.HasMultipleSessions();
  const bool has_loaded_session =
      session_coordinator_.GetLoadedSessionCount() > 0;
  const bool want_session_control = has_loaded_session || has_multiple_sessions;

  float dirty_width =
      ImGui::CalcTextSize(ICON_MD_FIBER_MANUAL_RECORD).x + item_spacing;
  const size_t active_idx = session_coordinator_.GetActiveSessionIndex();
  const size_t active_count = session_coordinator_.GetActiveSessionCount();
  std::string session_pill_preview;
  if (want_session_control) {
    const char* session_icon = session_coordinator_.IsProjectSession(active_idx)
                                   ? ICON_MD_FOLDER_SPECIAL
                                   : ICON_MD_LAYERS;
    const std::string pill_title = palette_utility::EllipsizeTextToWidth(
        session_coordinator_.GetSessionTitle(active_idx),
        gui::ScaledPx(180.0f));
    session_pill_preview =
        active_count > 1 ? absl::StrFormat("%s %s (%zu)", session_icon,
                                           pill_title, active_count)
                         : absl::StrFormat("%s %s", session_icon, pill_title);
  }
  const float session_pill_width =
      want_session_control ? CalcSmallButtonWidth(session_pill_preview.c_str())
                           : 0.0f;
  const float session_icon_width = CalcSmallButtonWidth(ICON_MD_LAYERS);

  const float available_width = region_end - menu_items_end - padding;

  // Minimum required width: just the bell (always visible)
  float required_width = CalcSmallButtonWidth(ICON_MD_NOTIFICATIONS);

  bool show_session = false;
  bool session_compact_only = false;
  if (want_session_control) {
    if ((required_width + session_pill_width + item_spacing) <=
        available_width) {
      show_session = true;
      session_compact_only = false;
      required_width += session_pill_width + item_spacing;
    } else if ((required_width + session_icon_width + item_spacing) <=
               available_width) {
      show_session = true;
      session_compact_only = true;
      required_width += session_icon_width + item_spacing;
    }
  }

  const bool show_dirty =
      has_dirty_rom && (required_width + dirty_width) <= available_width;
  if (show_dirty) {
    required_width += dirty_width;
  }

  const float appearance_width = GetMenuBarIconButtonWidth() + item_spacing;
  const bool show_appearance =
      required_width + appearance_width <= available_width;
  if (show_appearance) {
    required_width += appearance_width;
  }

  // Calculate start position (right-align within available space)
  float start_pos = std::max(menu_items_end, region_end - required_width);

  // =========================================================================
  // DRAW STATUS CLUSTER (shifts with dockspace)
  // =========================================================================
  ImGui::SameLine(start_pos);
  gui::StyleVarGuard item_spacing_guard(ImGuiStyleVar_ItemSpacing,
                                        ImVec2(item_spacing, 0.0f));

  // 1. Dirty badge - warning color dot
  if (show_dirty) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    gui::ColoredText(ICON_MD_FIBER_MANUAL_RECORD,
                     gui::ConvertColorToImVec4(theme.warning));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Unsaved changes: %s"),
                        current_rom->short_name().c_str());
    }
    ImGui::SameLine();
  }

  // 2. Session / project pill button
  if (show_session) {
    DrawSessionButton(session_compact_only);
    ImGui::SameLine();
  }

  if (show_appearance) {
    const bool light = gui::ThemeManager::Get().IsLightAppearance();
    if (DrawMenuBarIconButton(light ? ICON_MD_DARK_MODE "###AppearanceMode"
                                    : ICON_MD_LIGHT_MODE "###AppearanceMode",
                              light ? tr("Switch to dark appearance")
                                    : tr("Switch to light appearance"))) {
      // Apply before the next frame, after this menu's style scopes unwind.
      util::UiThreadQueue::Get().Post(
          [] { gui::ThemeManager::Get().ToggleStudioAppearance(); });
    }
    ImGui::SameLine();
  }

  // Notification bell (pass visibility flags for enhanced tooltip)
  DrawNotificationBell(show_dirty, has_dirty_rom, show_session,
                       has_multiple_sessions);

  // =========================================================================
  // DRAW RIGHT-SIDEBAR TOGGLE (fixed screen position)
  // =========================================================================
  if (has_panel_toggles) {
    float menu_bar_y = ImGui::GetCursorScreenPos().y;
    ImGui::SetCursorScreenPos(ImVec2(panel_screen_x, menu_bar_y));
    editor_manager_->right_drawer_manager()->DrawSidebarToggleButton();
  }

#ifdef __EMSCRIPTEN__
  // WASM toggle button - also at fixed position
  ImGui::SameLine();
  if (DrawMenuBarIconButton(ICON_MD_EXPAND_LESS,
                            "Hide menu bar (Alt to restore)")) {
    show_menu_bar_ = false;
  }
#endif
}

void UICoordinator::DrawMenuBarRestoreButton() {
  // Only draw when menu bar is hidden (primarily for WASM builds)
  if (show_menu_bar_) {
    return;
  }

  // Small floating button in top-left corner to restore menu bar
  ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize |
      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings;

  ImGui::SetNextWindowPos(ImVec2(8, 8));
  ImGui::SetNextWindowBgAlpha(0.7f);

  if (ImGui::Begin("##MenuBarRestore", nullptr, flags)) {
    gui::StyleColorGuard btn_guard(
        {{ImGuiCol_Button, gui::GetSurfaceContainerVec4()},
         {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighVec4()},
         {ImGuiCol_ButtonActive, gui::GetSurfaceContainerHighestVec4()},
         {ImGuiCol_Text, gui::GetPrimaryVec4()}});

    if (ImGui::Button(ICON_MD_FULLSCREEN_EXIT, ImVec2(32, 32))) {
      show_menu_bar_ = true;
    }

    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Show menu bar (Alt)"));
    }
  }
  ImGui::End();

  // Also check for Alt key to restore menu bar
  if (ImGui::IsKeyPressed(ImGuiKey_LeftAlt) ||
      ImGui::IsKeyPressed(ImGuiKey_RightAlt)) {
    show_menu_bar_ = true;
  }
}

void UICoordinator::DrawCornerRootSwitcherPill(
    const RootWorkspaceSwitcherConfig& config) {
  if (!ImGui::GetCurrentContext()) {
    return;
  }
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (!viewport) {
    return;
  }

  const float em = ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f;
  const auto safe_area = gui::LayoutHelpers::GetSafeAreaInsets();
  const float margin = std::max(gui::ScaledPx(8.0f), em * 0.6f);
  const ImVec2 anchor_pos(
      viewport->WorkPos.x + margin,
      viewport->WorkPos.y + viewport->WorkSize.y - safe_area.bottom - margin);

  const std::string visible_label =
      StatusBar::BuildRootSwitcherButtonLabel(config);
  const std::string button_label = visible_label + "###CornerRootSwitcherBtn";
  const ImVec2 btn_pad(em * 0.70f, em * 0.30f);
  const ImVec2 text_size = ImGui::CalcTextSize(visible_label.c_str());
  const ImVec2 pill_size(text_size.x + btn_pad.x * 2.0f,
                         text_size.y + btn_pad.y * 2.0f);

  ImGui::SetNextWindowPos(anchor_pos, ImGuiCond_Always, ImVec2(0.0f, 1.0f));
  ImGui::SetNextWindowSize(pill_size, ImGuiCond_Always);
  ImGui::SetNextWindowViewport(viewport->ID);

  constexpr ImGuiWindowFlags kPillFlags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground;

  gui::StyleVarGuard win_vars({
      {ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f)},
      {ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f)},
  });
  if (ImGui::Begin("##CornerRootWorkspaceSwitcher", nullptr, kPillFlags)) {
    ImVec4 pill_bg = gui::GetSurfaceContainerVec4();
    pill_bg.w = std::max(pill_bg.w, 0.90f);
    ImVec4 pill_hover = gui::GetSurfaceContainerHighVec4();
    pill_hover.w = std::max(pill_hover.w, 0.96f);
    ImVec4 pill_border = gui::GetOutlineVec4();
    pill_border.w = std::max(pill_border.w, 0.60f);

    {
      gui::StyleVarGuard btn_vars({
          {ImGuiStyleVar_FramePadding, btn_pad},
          {ImGuiStyleVar_FrameRounding,
           std::max(gui::ScaledPx(12.0f), em * 0.90f)},
          {ImGuiStyleVar_FrameBorderSize, 1.0f},
      });
      gui::StyleColorGuard btn_colors({
          {ImGuiCol_Button, pill_bg},
          {ImGuiCol_ButtonHovered, pill_hover},
          {ImGuiCol_ButtonActive, pill_hover},
          {ImGuiCol_Border, pill_border},
          {ImGuiCol_Text, gui::GetOnSurfaceVec4()},
      });

      if (ImGui::Button(button_label.c_str(), pill_size)) {
        ImGui::OpenPopup(StatusBar::kRootWorkspaceSwitcherPopupId);
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "CornerRootSwitcher/Button:RootWorkspaceSwitcher", "button",
          ImGui::GetItemID(), "Corner workspace switcher pill",
          {.label = visible_label,
           .window_name = "##CornerRootWorkspaceSwitcher"});
    }

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
      ImGui::SetTooltip(
          "%s", tr("Workspace Switcher (Activity Bar and Status Bar hidden)"));
    }

    if (ImGui::IsPopupOpen(StatusBar::kRootWorkspaceSwitcherPopupId)) {
      const ImVec2 btn_min = ImGui::GetItemRectMin();
      const ImVec2 btn_max = ImGui::GetItemRectMax();
      StatusBar::PrepareRootWorkspaceSwitcherPopupPosition(
          btn_min.x, btn_min.y, btn_max.x, btn_max.y);
      StatusBar::DrawRootWorkspaceSwitcherPopup(config);
    }
  }
  ImGui::End();
}

void UICoordinator::DrawNotificationBell(bool show_dirty, bool has_dirty_rom,
                                         bool show_session,
                                         bool has_multiple_sessions) {
  size_t unread = toast_manager_.GetUnreadCount();
  auto* current_rom = editor_manager_->GetCurrentRom();
  auto* right_panel = editor_manager_->right_drawer_manager();

  bool is_active =
      right_panel && right_panel->IsDrawerActive(
                         RightDrawerManager::DrawerType::kNotifications);

  if (DrawMenuBarIconButton(ICON_MD_NOTIFICATIONS, nullptr,
                            unread > 0 || is_active)) {
    if (right_panel) {
      right_panel->ToggleDrawer(RightDrawerManager::DrawerType::kNotifications);
      toast_manager_.MarkAllRead();
    }
  }

  // Enhanced tooltip showing notifications + hidden status items
  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();

    // Notifications
    if (unread > 0) {
      gui::ColoredTextF(gui::GetPrimaryVec4(), "%s %zu new notification%s",
                        ICON_MD_NOTIFICATIONS, unread, unread == 1 ? "" : "s");
    } else {
      gui::ColoredText(ICON_MD_NOTIFICATIONS " No new notifications",
                       gui::GetTextSecondaryVec4());
    }

    ImGui::TextDisabled(tr("Click to open Notifications panel"));

    // Show hidden status items if any
    if (!show_dirty && has_dirty_rom) {
      ImGui::Separator();
      gui::ColoredTextF(gui::ConvertColorToImVec4(
                            gui::ThemeManager::Get().GetCurrentTheme().warning),
                        ICON_MD_FIBER_MANUAL_RECORD " Unsaved changes: %s",
                        current_rom->short_name().c_str());
    }

    if (!show_session && has_multiple_sessions) {
      if (!show_dirty && has_dirty_rom) {
        // Already had a separator
      } else {
        ImGui::Separator();
      }
      gui::ColoredTextF(gui::GetTextSecondaryVec4(),
                        ICON_MD_LAYERS " %zu sessions active",
                        session_coordinator_.GetActiveSessionCount());
    }

    ImGui::EndTooltip();
  }
}

void UICoordinator::DrawSessionButton(bool compact_icon_only) {
  auto* current_rom = editor_manager_->GetCurrentRom();
  const size_t active_idx = session_coordinator_.GetActiveSessionIndex();
  const size_t active_count = session_coordinator_.GetActiveSessionCount();
  const bool active_is_project =
      session_coordinator_.IsProjectSession(active_idx);
  const std::string active_title =
      session_coordinator_.GetSessionTitle(active_idx);
  const std::string active_project_path =
      session_coordinator_.GetSessionProjectPath(active_idx);

  // Store button position for popup anchoring
  ImVec2 button_min = ImGui::GetCursorScreenPos();

  std::string tooltip;
  if (!active_project_path.empty()) {
    tooltip = absl::StrFormat("%s\nProject: %s\n%zu session(s) open (Ctrl+Tab)",
                              active_title, active_project_path, active_count);
  } else if (current_rom && current_rom->is_loaded()) {
    tooltip =
        absl::StrFormat("%s\nROM: %s\n%zu session(s) open (Ctrl+Tab)",
                        active_title, current_rom->filename(), active_count);
  } else {
    tooltip = absl::StrFormat("No ROM loaded\n%zu session(s) open (Ctrl+Tab)",
                              active_count);
  }

  std::string button_label;
  if (compact_icon_only) {
    button_label = std::string(ICON_MD_LAYERS) + "###SessionSwitcherBtn";
  } else {
    const char* icon =
        active_is_project ? ICON_MD_FOLDER_SPECIAL : ICON_MD_LAYERS;
    const std::string short_title = palette_utility::EllipsizeTextToWidth(
        active_title, gui::ScaledPx(180.0f));
    if (active_count > 1) {
      button_label = absl::StrFormat("%s %s (%zu)###SessionSwitcherBtn", icon,
                                     short_title, active_count);
    } else {
      button_label =
          absl::StrFormat("%s %s###SessionSwitcherBtn", icon, short_title);
    }
  }

  if (DrawMenuBarIconButton(button_label.c_str(), tooltip.c_str(),
                            active_count > 1)) {
    ImGui::OpenPopup("##SessionSwitcherPopup");
  }

  ImVec2 button_max = ImGui::GetItemRectMax();

  // Anchor popup to right edge within the active viewport's monitor bounds.
  const float popup_width = gui::ScaledPx(300.0f);
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float work_left = vp ? vp->WorkPos.x : 0.0f;
  const float work_right =
      vp ? (vp->WorkPos.x + vp->WorkSize.x) : ImGui::GetIO().DisplaySize.x;
  const float max_popup_x =
      std::max(work_left, work_right - popup_width - 10.0f);
  const float popup_x = std::clamp(button_min.x, work_left, max_popup_x);

  ImGui::SetNextWindowPos(ImVec2(popup_x, button_max.y + 2.0f),
                          ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(ImVec2(popup_width, 0.0f),
                                      ImVec2(gui::ScaledPx(420.0f), 10000.0f));

  // Session & project switcher popup
  if (ImGui::BeginPopup("##SessionSwitcherPopup")) {
    ImGui::TextDisabled("%s Open Projects & Sessions", ICON_MD_LAYERS);
    ImGui::Separator();

    const float close_btn_w =
        active_count > 1 ? ImGui::CalcTextSize(ICON_MD_CLOSE).x +
                               ImGui::GetStyle().FramePadding.x * 2.0f +
                               ImGui::GetStyle().ItemSpacing.x
                         : 0.0f;

    for (size_t i = 0; i < session_coordinator_.GetTotalSessionCount(); ++i) {
      if (session_coordinator_.IsSessionClosed(i))
        continue;

      auto* session =
          static_cast<RomSession*>(session_coordinator_.GetSession(i));
      if (!session)
        continue;

      gui::IdScope session_scope(static_cast<int>(i));

      const bool is_current = (i == active_idx);
      const bool is_project = session_coordinator_.IsProjectSession(i);
      const bool is_modified = session_coordinator_.IsSessionModified(i);
      const char* row_icon =
          is_project ? ICON_MD_FOLDER_SPECIAL : ICON_MD_DESCRIPTION;
      const std::string full_title = session_coordinator_.GetSessionTitle(i);

      std::optional<gui::StyleColorGuard> current_guard;
      if (is_current) {
        current_guard.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
      }

      const float row_text_w = std::max(gui::ScaledPx(120.0f),
                                        ImGui::GetContentRegionAvail().x -
                                            close_btn_w - gui::ScaledPx(36.0f));
      const std::string ellipsized =
          palette_utility::EllipsizeTextToWidth(full_title, row_text_w);
      const std::string label =
          absl::StrFormat("%s %s%s##SessionItem_%zu", row_icon, ellipsized,
                          is_modified ? " *" : "", i);

      const float select_w =
          active_count > 1
              ? std::max(1.0f, ImGui::GetContentRegionAvail().x - close_btn_w)
              : 0.0f;
      if (ImGui::Selectable(label.c_str(), is_current, 0,
                            ImVec2(select_w, 0.0f))) {
        editor_manager_->RequestSwitchToSession(i);
        ImGui::CloseCurrentPopup();
      }

      if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(full_title.c_str());
        const std::string project_path =
            session_coordinator_.GetSessionProjectPath(i);
        if (!project_path.empty()) {
          ImGui::TextDisabled("Project: %s", project_path.c_str());
        }
        if (session->rom.is_loaded() && !session->filepath.empty()) {
          ImGui::TextDisabled("ROM: %s", session->filepath.c_str());
        }
        if (is_modified) {
          ImGui::TextColored(gui::GetWarningColor(), "Unsaved changes");
        }
        ImGui::EndTooltip();
      }

      if (active_count > 1) {
        current_guard.reset();
        ImGui::SameLine();
        gui::StyleColorGuard close_guard(
            {{ImGuiCol_Button,
              gui::ThemeManager::Get().GetCurrentTheme().button.WithAlpha(
                  0.0f)},
             {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighVec4()},
             {ImGuiCol_Text, is_modified ? gui::GetWarningVec4()
                                         : gui::GetTextSecondaryVec4()}});
        if (gui::SmallIconButton(ICON_MD_CLOSE "##CloseSessionBtn")) {
          ImGui::CloseCurrentPopup();
          util::UiThreadQueue::Get().Post([mgr = editor_manager_, i]() {
            if (mgr) {
              mgr->RequestCloseSession(i);
            }
          });
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
          ImGui::SetTooltip("%s", is_modified ? "Close session (unsaved edits)"
                                              : "Close session");
        }
      }
    }

    // Recent Projects section
    if (welcome_screen_) {
      welcome_screen_->recent_projects().Refresh();
      std::vector<const RecentProject*> switchable_projects;
      constexpr size_t kMaxRecentProjects = 8;
      for (const auto& entry : welcome_screen_->recent_projects().entries()) {
        if (switchable_projects.size() >= kMaxRecentProjects) {
          break;
        }
        if (entry.is_missing || entry.unavailable) {
          continue;
        }
        std::filesystem::path entry_path(entry.filepath);
        while (!entry_path.empty() && !entry_path.has_filename() &&
               entry_path.has_parent_path()) {
          entry_path = entry_path.parent_path();
        }
        const std::string ext =
            absl::AsciiStrToLower(entry_path.extension().string());
        const bool is_project_entry = entry.item_type == "Project" ||
                                      ext == ".yaze" || ext == ".yazeproj" ||
                                      ext == ".zsproj";
        if (!is_project_entry ||
            session_coordinator_.FindSessionByProjectPath(entry.filepath)
                .has_value()) {
          continue;
        }
        bool already_listed = false;
        for (const auto* existing : switchable_projects) {
          if (SessionCoordinator::ProjectPathsReferToSameProject(
                  entry.filepath, existing->filepath)) {
            already_listed = true;
            break;
          }
        }
        if (!already_listed) {
          switchable_projects.push_back(&entry);
        }
      }

      if (!switchable_projects.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s Switch to Recent Project", ICON_MD_HISTORY);
        for (size_t r = 0; r < switchable_projects.size(); ++r) {
          const RecentProject* entry = switchable_projects[r];
          const std::string& display_name =
              !entry->display_name_override.empty()
                  ? entry->display_name_override
                  : SessionCoordinator::FormatProjectPathLabel(entry->filepath);
          const std::string ellipsized_recent =
              palette_utility::EllipsizeTextToWidth(
                  display_name, std::max(gui::ScaledPx(140.0f),
                                         ImGui::GetContentRegionAvail().x -
                                             gui::ScaledPx(32.0f)));
          const std::string label =
              absl::StrFormat("%s %s##RecentProject_%zu",
                              ICON_MD_FOLDER_SPECIAL, ellipsized_recent, r);
          if (ImGui::Selectable(label.c_str())) {
            ImGui::CloseCurrentPopup();
            const std::string target_path = entry->filepath;
            util::UiThreadQueue::Get().Post(
                [mgr = editor_manager_, target_path]() {
                  if (mgr) {
                    mgr->RequestOpenRomOrProject(target_path);
                  }
                });
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            ImGui::SetTooltip("%s\nClick to open in a new session",
                              entry->filepath.c_str());
          }
        }
      }
    }

    ImGui::Separator();
    if (ImGui::Selectable(ICON_MD_FOLDER_OPEN " Open Project...")) {
      ImGui::CloseCurrentPopup();
      util::UiThreadQueue::Get().Post([mgr = editor_manager_]() {
        if (mgr) {
          mgr->RequestOpenProject();
        }
      });
    }
    if (ImGui::Selectable(ICON_MD_TAB " Session Switcher... (Ctrl+Tab)")) {
      ImGui::CloseCurrentPopup();
      session_coordinator_.ShowSessionSwitcher();
    }

    ImGui::EndPopup();
  }
}

// ============================================================================
// Session UI Delegation
// ============================================================================
// All session-related UI is now managed by SessionCoordinator to eliminate
// duplication. UICoordinator methods delegate to SessionCoordinator.

void UICoordinator::ShowSessionSwitcher() {
  session_coordinator_.ShowSessionSwitcher();
}

bool UICoordinator::IsSessionSwitcherVisible() const {
  return session_coordinator_.IsSessionSwitcherVisible();
}

void UICoordinator::SetSessionSwitcherVisible(bool visible) {
  if (visible) {
    session_coordinator_.ShowSessionSwitcher();
  } else {
    session_coordinator_.HideSessionSwitcher();
  }
}

void UICoordinator::ShowCommandPalette(const char* initial_query) {
  if (!show_command_palette_) {
    command_palette_prev_window_name_.clear();
    if (ImGuiContext* ctx = ImGui::GetCurrentContext();
        ctx && ctx->NavWindow && ctx->NavWindow->Name) {
      const std::string_view nav_name(ctx->NavWindow->Name);
      if (nav_name.find("Command Palette") == std::string_view::npos) {
        command_palette_prev_window_name_ = std::string(nav_name);
      }
    }
    command_palette_category_filter_ = CommandPalette::kCategoryAll;
  }
  const size_t session_id = session_coordinator_.GetActiveSessionId();
  if (command_palette_initialized_) {
    RefreshCommandPalette(session_id);
  } else {
    InitializeCommandPalette(session_id);
  }
  if (initial_query != nullptr) {
    std::snprintf(command_palette_query_, sizeof(command_palette_query_), "%s",
                  initial_query);
    command_palette_selected_idx_ = 0;
  }
  command_palette_refocus_input_ = true;
  command_palette_scroll_to_selected_ = true;
  show_command_palette_ = true;
}

void UICoordinator::ShowPanelFinder() {
  // Consolidate window discovery into the command palette (`window:` prefix).
  ShowCommandPalette("window: ");
}

void UICoordinator::SetMainWorkspaceActions(std::function<bool()> can_show,
                                            std::function<void()> show) {
  can_show_main_workspace_ = std::move(can_show);
  show_main_workspace_ = std::move(show);
}

void UICoordinator::SetCommandPaletteVisible(bool visible) {
  if (visible) {
    ShowCommandPalette();
    return;
  }
  show_command_palette_ = false;
}

// Emulator visibility delegates to WorkspaceWindowManager (single source of truth)
bool UICoordinator::IsEmulatorVisible() const {
  size_t session_id = session_coordinator_.GetActiveSessionId();
  auto emulator_windows =
      window_manager_.GetWindowsInCategory(session_id, "Emulator");
  for (const auto& window : emulator_windows) {
    if (window.visibility_flag && *window.visibility_flag) {
      return true;
    }
  }
  return false;
}

void UICoordinator::SetEmulatorVisible(bool visible) {
  size_t session_id = session_coordinator_.GetActiveSessionId();
  if (visible) {
    auto default_windows =
        LayoutPresets::GetDefaultWindows(EditorType::kEmulator);
    for (const auto& window_id : default_windows) {
      window_manager_.OpenWindow(session_id, window_id);
    }
  } else {
    window_manager_.HideAllWindowsInCategory(session_id, "Emulator");
  }
}

// Assembly editor visibility: same delegation pattern as the emulator. The
// `show_asm_editor_` boolean was a parallel source of truth that could drift
// when the user closed a single Assembly panel via its window close button;
// reading through the category means the user's last interaction always wins.
bool UICoordinator::IsAsmEditorVisible() const {
  size_t session_id = session_coordinator_.GetActiveSessionId();
  auto windows = window_manager_.GetWindowsInCategory(session_id, "Assembly");
  for (const auto& window : windows) {
    if (window.visibility_flag && *window.visibility_flag) {
      return true;
    }
  }
  return false;
}

void UICoordinator::SetAsmEditorVisible(bool visible) {
  size_t session_id = session_coordinator_.GetActiveSessionId();
  if (visible) {
    auto default_windows =
        LayoutPresets::GetDefaultWindows(EditorType::kAssembly);
    for (const auto& window_id : default_windows) {
      window_manager_.OpenWindow(session_id, window_id);
    }
  } else {
    window_manager_.HideAllWindowsInCategory(session_id, "Assembly");
  }
}

// ============================================================================
// Layout and Window Management UI
// ============================================================================

void UICoordinator::DrawLayoutPresets() {
  // TODO: [EditorManagerRefactor] Implement full layout preset UI with
  // save/load For now, this is accessed via Window menu items that call
  // workspace_manager directly
}

void UICoordinator::DrawWelcomeScreen() {
  // ============================================================================
  // CENTRALIZED WELCOME SCREEN LOGIC (using StartupSurface state)
  // ============================================================================
  // Uses ShouldShowWelcome() as single source of truth
  // Auto-transitions to Dashboard on ROM load
  // Activity Bar hidden when welcome is visible
  // ============================================================================

  if (!editor_manager_) {
    LOG_ERROR("UICoordinator",
              "EditorManager is null - cannot check ROM state");
    return;
  }

  if (!welcome_screen_) {
    LOG_ERROR("UICoordinator", "WelcomeScreen object is null - cannot render");
    return;
  }

  // Check ROM state and update startup surface accordingly
  auto* current_rom = editor_manager_->GetCurrentRom();
  bool rom_is_loaded = current_rom && current_rom->is_loaded();

  // Auto-transition: ROM loaded -> Dashboard or Editor
  if (rom_is_loaded && current_startup_surface_ == StartupSurface::kWelcome) {
    if (welcome_screen_manually_closed_) {
      SetStartupSurface(StartupSurface::kEditor);
    } else {
      SetStartupSurface(StartupSurface::kDashboard);
    }
  }

  // Auto-transition: ROM unloaded -> Welcome (reset to welcome state)
  if (!rom_is_loaded && current_startup_surface_ != StartupSurface::kWelcome &&
      !welcome_screen_manually_closed_) {
    SetStartupSurface(StartupSurface::kWelcome);
  }

  // Use centralized visibility check
  if (!ShouldShowWelcome()) {
    // Project creation can start from the menu or command palette while the
    // welcome surface is hidden.
    new_project_dialog_.Draw();
    return;
  }

  // Provide context state for first-run guidance.
  welcome_screen_->SetContextState(rom_is_loaded);

  // Update recent projects before showing (cheap no-op when the
  // RecentFilesManager generation counter hasn't changed).
  welcome_screen_->RefreshRecentProjects();

  // Pass layout offsets so welcome screen centers within dockspace region
  // Note: Activity Bar is hidden when welcome is shown, so left_offset = 0
  float left_offset =
      ShouldShowActivityBar() ? editor_manager_->GetLeftLayoutOffset() : 0.0f;
  float right_offset = editor_manager_->GetRightLayoutOffset();
  welcome_screen_->SetLayoutOffsets(left_offset, right_offset);

  // Show the welcome screen window
  bool is_open = true;
  welcome_screen_->Show(&is_open);

  // Draw after the welcome window so the modal layers above it.
  new_project_dialog_.Draw();

  // If user closed it via X button, respect that and transition to appropriate state
  if (!is_open) {
    welcome_screen_manually_closed_ = true;
    // Transition to Dashboard if ROM loaded, stay in Editor state otherwise
    if (rom_is_loaded) {
      SetStartupSurface(StartupSurface::kDashboard);
    }
  }
}

void UICoordinator::DrawProjectHelp() {
  // TODO: [EditorManagerRefactor] Implement project help dialog
  // Show context-sensitive help based on current editor and ROM state
}

void UICoordinator::DrawWorkspacePresetDialogs() {
  const ImVec2 viewport_size = ImGui::GetMainViewport()
                                   ? ImGui::GetMainViewport()->WorkSize
                                   : ImVec2(1280.0f, 720.0f);
  const auto preset_bounds = ChromeLayoutSolver::ConstrainModalSize(
      ImVec2(380.0f, 200.0f), ImVec2(240.0f, 140.0f), viewport_size, 0.95f);

  if (show_save_workspace_preset_) {
    ImGui::SetNextWindowSize(preset_bounds.initial_size, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(preset_bounds.min_size,
                                        preset_bounds.max_size);
    ImGui::Begin("Save Workspace Preset", &show_save_workspace_preset_,
                 ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::InputText(tr("Name"), workspace_preset_name_,
                     IM_ARRAYSIZE(workspace_preset_name_));
    if (ImGui::Button(tr("Save"), gui::kDefaultModalSize)) {
      if (strlen(workspace_preset_name_) > 0) {
        editor_manager_->SaveWorkspacePreset(workspace_preset_name_);
        toast_manager_.Show("Preset saved", editor::ToastType::kSuccess);
        show_save_workspace_preset_ = false;
        workspace_preset_name_[0] = '\0';
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"), gui::kDefaultModalSize)) {
      show_save_workspace_preset_ = false;
      workspace_preset_name_[0] = '\0';
    }
    ImGui::End();
  }

  if (show_load_workspace_preset_) {
    ImGui::SetNextWindowSize(preset_bounds.initial_size, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(preset_bounds.min_size,
                                        preset_bounds.max_size);
    ImGui::Begin("Load Workspace Preset", &show_load_workspace_preset_,
                 ImGuiWindowFlags_AlwaysAutoResize);

    // Lazy load workspace presets when UI is accessed
    editor_manager_->RefreshWorkspacePresets();

    const auto preset_names = editor_manager_->GetWorkspacePresets();
    if (preset_names.empty()) {
      ImGui::Text(tr("No presets found"));
    } else {
      for (const auto& name : preset_names) {
        gui::IdScope preset_scope(name.c_str());
        if (ImGui::Selectable(name.c_str(), false,
                              ImGuiSelectableFlags_AllowOverlap)) {
          editor_manager_->LoadWorkspacePreset(name);
          show_load_workspace_preset_ = false;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Delete"))) {
          editor_manager_->DeleteWorkspacePreset(name);
        }
      }
    }
    ImGui::End();
  }
}

void UICoordinator::DrawWindowManagementUI() {
  // TODO: [EditorManagerRefactor] Implement window management dialog
  // Provide UI for toggling window visibility, managing docking, etc.
}

void UICoordinator::DrawAllPopups() {
  // Draw all registered popups
  popup_manager_.DrawPopups();
}

void UICoordinator::ShowPopup(const std::string& popup_name) {
  popup_manager_.Show(popup_name.c_str());
}

void UICoordinator::HidePopup(const std::string& popup_name) {
  popup_manager_.Hide(popup_name.c_str());
}

void UICoordinator::ShowDisplaySettings() {
  // Display Settings is now a popup managed by PopupManager
  // Delegate directly to PopupManager instead of UICoordinator
  popup_manager_.Show(PopupID::kDisplaySettings);
}

// ============================================================================
// Sidebar visibility delegates to WorkspaceWindowManager
// ============================================================================

void UICoordinator::TogglePanelSidebar() {
  window_manager_.ToggleSidebarVisibility();
}

bool UICoordinator::IsPanelSidebarVisible() const {
  return window_manager_.IsSidebarVisible();
}

void UICoordinator::SetPanelSidebarVisible(bool visible) {
  window_manager_.SetSidebarVisible(visible);
}

void UICoordinator::ShowAllWindows() {
  window_delegate_.ShowAllWindows();
}

void UICoordinator::HideAllWindows() {
  window_delegate_.HideAllWindows();
}

// Material Design component helpers
void UICoordinator::DrawMaterialButton(const std::string& text,
                                       const std::string& icon,
                                       const ImVec4& color,
                                       std::function<void()> callback,
                                       bool enabled) {
  std::optional<gui::StyleColorGuard> disabled_guard;
  if (!enabled) {
    disabled_guard.emplace(std::initializer_list<gui::StyleColorGuard::Entry>{
        {ImGuiCol_Button, gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_Text, gui::GetOnSurfaceVariantVec4()}});
  }

  std::string button_text =
      absl::StrFormat("%s %s", icon.c_str(), text.c_str());
  if (ImGui::Button(button_text.c_str())) {
    if (enabled && callback) {
      callback();
    }
  }
}

// Layout and positioning helpers
void UICoordinator::CenterWindow(const std::string& window_name) {
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                          ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
}

void UICoordinator::PositionWindow(const std::string& window_name, float x,
                                   float y) {
  ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Appearing);
}

void UICoordinator::SetWindowSize(const std::string& window_name, float width,
                                  float height) {
  ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
}

void UICoordinator::SaveCommandPaletteHistory() {
  auto config_dir = util::PlatformPaths::GetConfigDirectory();
  if (config_dir.ok()) {
    std::filesystem::path history_file = *config_dir / "command_history.json";
    command_palette_.SaveHistory(history_file.string());
  }
}

void UICoordinator::ExecutePaletteCommand(const std::string& name,
                                          std::function<void()> callback) {
  if (!callback)
    return;
  // Close first: the callback may reopen the palette (e.g. Window Finder
  // seeds "window: ") or refresh providers, which must not be undone here.
  show_command_palette_ = false;
  command_palette_prev_window_name_.clear();
  callback();
  if (command_palette_.RecordUsage(name)) {
    SaveCommandPaletteHistory();
  }
}

namespace {

void DrawHighlightedPaletteLabel(ImDrawList* draw_list, const ImVec2& pos,
                                 const ImVec2& clip_max,
                                 const std::string& label,
                                 const std::vector<CommandMatchSpan>& spans,
                                 ImU32 normal_col, ImU32 highlight_col,
                                 ImU32 highlight_bg) {
  if (!draw_list || label.empty()) {
    return;
  }
  draw_list->PushClipRect(ImVec2(pos.x - 1.0f, pos.y - 1.0f), clip_max, true);
  if (spans.empty()) {
    draw_list->AddText(pos, normal_col, label.c_str(),
                       label.c_str() + label.size());
    draw_list->PopClipRect();
    return;
  }

  float x = pos.x;
  const float line_h = ImGui::GetTextLineHeight();
  size_t cursor = 0;
  for (const auto& span : spans) {
    if (span.start > label.size()) {
      break;
    }
    const size_t clamped_end = std::min(label.size(), span.start + span.length);
    if (span.start > cursor) {
      const char* seg_begin = label.data() + cursor;
      const char* seg_end = label.data() + span.start;
      draw_list->AddText(ImVec2(x, pos.y), normal_col, seg_begin, seg_end);
      x += ImGui::CalcTextSize(seg_begin, seg_end).x;
    }
    if (clamped_end > span.start) {
      const char* hi_begin = label.data() + span.start;
      const char* hi_end = label.data() + clamped_end;
      const float hi_w = ImGui::CalcTextSize(hi_begin, hi_end).x;
      draw_list->AddRectFilled(ImVec2(x - 1.0f, pos.y - 1.0f),
                               ImVec2(x + hi_w + 1.0f, pos.y + line_h + 1.0f),
                               highlight_bg, 2.5f);
      draw_list->AddText(ImVec2(x, pos.y), highlight_col, hi_begin, hi_end);
      x += hi_w;
    }
    cursor = clamped_end;
  }
  if (cursor < label.size()) {
    const char* tail_begin = label.data() + cursor;
    const char* tail_end = label.data() + label.size();
    draw_list->AddText(ImVec2(x, pos.y), normal_col, tail_begin, tail_end);
  }
  draw_list->PopClipRect();
}

}  // namespace

void UICoordinator::DrawCommandPalette() {
  if (!show_command_palette_)
    return;

  // Initialize command palette on first use
  if (!command_palette_initialized_) {
    InitializeCommandPalette(session_coordinator_.GetActiveSessionId());
  }

  using namespace ImGui;
  auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  const ImGuiViewport* cp_viewport = GetMainViewport();
  ImVec2 cp_work_pos = cp_viewport ? cp_viewport->WorkPos : ImVec2(0.0f, 0.0f);
  ImVec2 cp_work_size =
      cp_viewport ? cp_viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  if ((GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
    if (ImGuiContext* ctx = GetCurrentContext();
        ctx != nullptr && ctx->NavWindow != nullptr &&
        ctx->NavWindow->Viewport != nullptr &&
        ctx->NavWindow->Viewport != cp_viewport) {
      const ImVec2 nav_center = ctx->NavWindow->Viewport->GetCenter();
      for (const auto& mon : GetPlatformIO().Monitors) {
        if (mon.WorkSize.x > 1.0f && mon.WorkSize.y > 1.0f &&
            nav_center.x >= mon.WorkPos.x &&
            nav_center.x <= mon.WorkPos.x + mon.WorkSize.x &&
            nav_center.y >= mon.WorkPos.y &&
            nav_center.y <= mon.WorkPos.y + mon.WorkSize.y) {
          cp_work_pos = mon.WorkPos;
          cp_work_size = mon.WorkSize;
          break;
        }
      }
    }
  }
  const auto cp_bounds = ChromeLayoutSolver::ConstrainModalSize(
      ImVec2(800.0f, 600.0f), ImVec2(280.0f, 240.0f), cp_work_size, 0.95f);
  SetNextWindowPos(ImVec2(cp_work_pos.x + cp_work_size.x * 0.5f,
                          cp_work_pos.y + cp_work_size.y * 0.5f),
                   ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  SetNextWindowSize(cp_bounds.initial_size, ImGuiCond_Appearing);
  SetNextWindowSizeConstraints(cp_bounds.min_size, cp_bounds.max_size);

  bool show_palette = true;
  bool close_requested = false;
  // Deferred so the callback runs after End() (it may open other windows).
  std::string pending_name;
  std::function<void()> pending_callback;

  if (Begin(absl::StrFormat("%s Command Palette", ICON_MD_SEARCH).c_str(),
            &show_palette, ImGuiWindowFlags_NoCollapse)) {
    const bool appearing = IsWindowAppearing();
    if (appearing) {
      command_palette_selected_idx_ = 0;
      command_palette_scroll_to_selected_ = true;
    }

    // Search input owns keyboard focus; list navigation is driven by the
    // keys below, not by ImGui nav focus.
    SetNextItemWidth(-100);
    if (appearing || command_palette_refocus_input_) {
      SetKeyboardFocusHere();
      command_palette_refocus_input_ = false;
    }
    bool input_changed = InputTextWithHint(
        "##cmd_query",
        absl::StrFormat("%s Search…  try room 4A  map 1B  msg #12  drawer:  "
                        "window:  layout:",
                        ICON_MD_SEARCH)
            .c_str(),
        command_palette_query_, IM_ARRAYSIZE(command_palette_query_),
        // CallbackHistory makes the input claim Up/Down so ImGui nav does not
        // steal focus; the no-op callback leaves the text alone and the keys
        // are read below for list navigation.
        ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CallbackHistory,
        [](ImGuiInputTextCallbackData*) { return 0; });

    SameLine();
    if (Button(absl::StrFormat("%s Clear", ICON_MD_CLEAR).c_str())) {
      command_palette_query_[0] = '\0';
      input_changed = true;
    }
    if (input_changed) {
      command_palette_selected_idx_ = 0;
      command_palette_scroll_to_selected_ = true;
    }

    Separator();

    // One ranked list: an optional go-to row first, then scored commands.
    const std::string query(command_palette_query_);
    std::optional<CommandEntry> goto_row;
    if (auto go_to = ParseGotoQuery(query)) {
      int map_count = zelda3::kNumOverworldMaps;
      const size_t session_id = session_coordinator_.GetActiveSessionId();
      if (go_to->kind == GotoKind::kOverworldMap) {
        auto* session = session_coordinator_.GetActiveRomSession();
        const auto index = EditorTypeIndex(EditorType::kOverworld);
        auto* overworld = session ? static_cast<OverworldEditor*>(
                                        session->editors.GetExistingEditor(
                                            EditorType::kOverworld))
                                  : nullptr;
        // ROM reload clears this asset flag before replacing the old model.
        // Do not borrow its materialized count until the new load commits.
        if (session && session->rom.is_loaded() &&
            session->editor_assets_loaded[index] && overworld &&
            overworld->overworld().is_loaded()) {
          map_count = overworld->overworld().materialized_map_count();
          command_palette_goto_rom_sha256_.clear();
        } else if (session && session->rom.is_loaded()) {
          const auto identity = session->rom_baseline
                                    ? session->rom_baseline->backing_sha256
                                    : std::string();
          const bool cacheable = !session->rom.dirty() && !identity.empty();
          if (!cacheable || command_palette_goto_session_ != session_id ||
              command_palette_goto_rom_ != &session->rom ||
              command_palette_goto_rom_sha256_ != identity) {
            const auto layout = session->rom.InspectLyraLayout();
            command_palette_goto_map_count_ =
                rom::IsNativeSpecialOverworldLayout(layout)
                    ? layout.capacity
                    : zelda3::kNumOverworldMaps;
            if (cacheable) {
              command_palette_goto_session_ = session_id;
              command_palette_goto_rom_ = &session->rom;
              command_palette_goto_rom_sha256_ = identity;
            } else {
              // Pending edits do not remove valid native navigation. Inspect
              // current bytes, but never reuse a clean backing identity.
              command_palette_goto_rom_sha256_.clear();
            }
          }
          map_count = command_palette_goto_map_count_;
        } else {
          // An unloaded session cannot borrow a previous ROM's capacity.
          command_palette_goto_rom_sha256_.clear();
        }
        go_to = ParseGotoQuery(query, map_count);
      }
      goto_row = BuildGotoEntry(*go_to, session_id, map_count);
    }
    if (query != command_palette_cached_query_ ||
        command_palette_.generation() != command_palette_cached_generation_) {
      command_palette_cached_matches_ = command_palette_.Search(query);
      command_palette_cached_query_ = query;
      command_palette_cached_generation_ = command_palette_.generation();
    }

    // Faceted category filter chips (All, Recent, plus populated categories)
    // with tabular counts so digits never jitter while filtering.
    auto facets =
        CommandPalette::BuildCategoryFacets(command_palette_cached_matches_);
    if (command_palette_category_filter_ != CommandPalette::kCategoryAll) {
      const bool active_present = std::any_of(
          facets.begin(), facets.end(), [&](const CommandCategoryFacet& f) {
            return f.category == command_palette_category_filter_;
          });
      if (!active_present) {
        facets.push_back(
            CommandCategoryFacet{command_palette_category_filter_, 0});
      }
    }
    {
      const ImGuiStyle& style = GetStyle();
      const float row_right =
          GetCursorScreenPos().x + GetContentRegionAvail().x;
      gui::ScopedTabularFont tabular;
      gui::StyleVarGuard chip_vars(
          {{ImGuiStyleVar_FrameRounding, style.FrameRounding + 6.0f},
           {ImGuiStyleVar_FramePadding,
            ImVec2(std::max(8.0f, style.FramePadding.x),
                   std::max(2.0f, style.FramePadding.y * 0.65f))}});
      for (size_t fi = 0; fi < facets.size(); ++fi) {
        const auto& facet = facets[fi];
        const bool is_active =
            (command_palette_category_filter_ == facet.category);
        const std::string chip_text =
            absl::StrFormat("%s (%d)", facet.category, facet.count);
        const float chip_w =
            CalcTextSize(chip_text.c_str()).x + style.FramePadding.x * 2.0f;
        if (fi > 0 &&
            GetItemRectMax().x + style.ItemSpacing.x + chip_w <= row_right) {
          SameLine();
        }
        std::optional<gui::StyleColorGuard> active_guard;
        if (is_active) {
          active_guard.emplace(
              std::initializer_list<gui::StyleColorGuard::Entry>{
                  {ImGuiCol_Button,
                   gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.28f))},
                  {ImGuiCol_ButtonHovered,
                   gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.40f))},
                  {ImGuiCol_ButtonActive,
                   gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.50f))},
                  {ImGuiCol_Text,
                   gui::ConvertColorToImVec4(theme.text_primary)},
              });
        }
        const std::string chip_id =
            absl::StrFormat("%s##cp_facet_%s", chip_text, facet.category);
        if (Button(chip_id.c_str())) {
          command_palette_category_filter_ = facet.category;
          command_palette_selected_idx_ = 0;
          command_palette_scroll_to_selected_ = true;
          command_palette_refocus_input_ = true;
        }
      }
    }
    Separator();

    const auto filtered_matches = CommandPalette::FilterMatchesByCategory(
        command_palette_cached_matches_, command_palette_category_filter_);
    const bool include_goto =
        goto_row.has_value() &&
        (command_palette_category_filter_ == CommandPalette::kCategoryAll ||
         goto_row->category == command_palette_category_filter_);
    const int goto_offset = include_goto ? 1 : 0;
    auto row_at = [&](int i) -> const CommandEntry& {
      if (include_goto && i == 0)
        return *goto_row;
      return filtered_matches[i - goto_offset].entry;
    };

    // Keyboard navigation (mirrors the Window Finder).
    const int row_count =
        goto_offset + static_cast<int>(filtered_matches.size());
    const bool palette_focused =
        IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (palette_focused && row_count > 0) {
      constexpr int kPageStep = 10;
      int idx = command_palette_selected_idx_;
      if (IsKeyPressed(ImGuiKey_DownArrow))
        idx++;
      if (IsKeyPressed(ImGuiKey_UpArrow))
        idx--;
      if (IsKeyPressed(ImGuiKey_PageDown))
        idx += kPageStep;
      if (IsKeyPressed(ImGuiKey_PageUp))
        idx -= kPageStep;
      if (IsKeyPressed(ImGuiKey_Home, false))
        idx = 0;
      if (IsKeyPressed(ImGuiKey_End, false))
        idx = row_count - 1;
      idx = std::clamp(idx, 0, row_count - 1);
      if (idx != command_palette_selected_idx_) {
        command_palette_selected_idx_ = idx;
        command_palette_scroll_to_selected_ = true;
      }
    }
    command_palette_selected_idx_ =
        row_count > 0
            ? std::clamp(command_palette_selected_idx_, 0, row_count - 1)
            : 0;
    if (palette_focused && (IsKeyPressed(ImGuiKey_Enter, false) ||
                            IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
      if (row_count > 0) {
        const CommandEntry& selected = row_at(command_palette_selected_idx_);
        if (selected.enabled && selected.callback) {
          pending_name = selected.name;
          pending_callback = selected.callback;
        } else {
          if (!selected.note.empty())
            toast_manager_.Show(selected.note, ToastType::kWarning);
          // Enter deactivated the input; keep typing possible.
          command_palette_refocus_input_ = true;
        }
      }
    }
    if (palette_focused && IsKeyPressed(ImGuiKey_Escape, false)) {
      close_requested = true;
    }

    const float footer_reserve = GetFrameHeightWithSpacing() + 8.0f;
    if (row_count == 0) {
      if (BeginChild("##CommandPaletteEmpty", ImVec2(0, -footer_reserve),
                     ImGuiChildFlags_Borders)) {
        const std::string detail =
            query.empty()
                ? absl::StrFormat("No commands in %s.",
                                  command_palette_category_filter_)
                : absl::StrFormat("No commands match \"%s\" in %s.", query,
                                  command_palette_category_filter_);
        gui::EmptyStateOptions empty;
        empty.icon = ICON_MD_SEARCH_OFF;
        empty.title = tr("No matching commands");
        empty.detail = detail.c_str();
        empty.action_label = tr("Clear filter");
        empty.on_action = [this]() {
          command_palette_query_[0] = '\0';
          command_palette_category_filter_ = CommandPalette::kCategoryAll;
          command_palette_selected_idx_ = 0;
          command_palette_scroll_to_selected_ = true;
          command_palette_refocus_input_ = true;
        };
        gui::DrawEmptyState(empty);
      }
      EndChild();
    } else if (gui::LayoutHelpers::BeginTableWithTheming(
                   "CommandPaletteTable", 3,
                   ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                       ImGuiTableFlags_SizingStretchProp,
                   ImVec2(0, -footer_reserve))) {
      TableSetupScrollFreeze(0, 1);
      TableSetupColumn("Command", ImGuiTableColumnFlags_WidthStretch, 0.56f);
      TableSetupColumn("Category", ImGuiTableColumnFlags_WidthStretch, 0.19f);
      TableSetupColumn("Shortcut", ImGuiTableColumnFlags_WidthStretch, 0.25f);
      TableHeadersRow();

      const ImU32 normal_col = ColorConvertFloat4ToU32(
          gui::ConvertColorToImVec4(theme.text_primary));
      const ImU32 disabled_col = ColorConvertFloat4ToU32(
          gui::ConvertColorToImVec4(theme.text_disabled));
      const ImU32 highlight_col =
          ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.accent));
      const ImU32 highlight_bg = ColorConvertFloat4ToU32(
          gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.20f)));
      const ImU32 recent_icon_col = ColorConvertFloat4ToU32(
          gui::ConvertColorToImVec4(theme.text_secondary));
      const float text_h = GetTextLineHeight();

      ImGuiListClipper clipper;
      clipper.Begin(row_count);
      if (command_palette_scroll_to_selected_ &&
          command_palette_selected_idx_ >= 0 &&
          command_palette_selected_idx_ < row_count) {
        clipper.IncludeItemByIndex(command_palette_selected_idx_);
      }
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const CommandEntry& cmd = row_at(i);

          TableNextRow();
          TableNextColumn();

          {
            gui::IdScope cmd_scope(i);
            const bool is_selected = (i == command_palette_selected_idx_);
            const ImGuiSelectableFlags flags =
                ImGuiSelectableFlags_SpanAllColumns |
                (cmd.enabled ? ImGuiSelectableFlags_None
                             : ImGuiSelectableFlags_Disabled);
            const ImVec2 cell_pos = GetCursorScreenPos();
            const float cell_w = GetContentRegionAvail().x;
            if (Selectable("##cmd_row", is_selected, flags)) {
              command_palette_selected_idx_ = i;
              if (cmd.enabled && cmd.callback) {
                pending_name = cmd.name;
                pending_callback = cmd.callback;
              }
            }
            if (is_selected && command_palette_scroll_to_selected_) {
              SetScrollHereY(0.5f);
              command_palette_scroll_to_selected_ = false;
            }
            if (!cmd.note.empty() || !cmd.description.empty()) {
              if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                SetTooltip("%s", cmd.note.empty() ? cmd.description.c_str()
                                                  : cmd.note.c_str());
              }
            }

            // Draw highlighted command label + subtle recency glyph inside col 0.
            ImDrawList* draw_list = GetWindowDrawList();
            float label_x = cell_pos.x + 2.0f;
            if (cmd.usage_count > 0) {
              draw_list->AddText(ImVec2(label_x, cell_pos.y), recent_icon_col,
                                 ICON_MD_HISTORY);
              label_x += CalcTextSize(ICON_MD_HISTORY " ").x;
            }
            const auto spans =
                CommandPalette::ComputeMatchSpans(cmd.name, query);
            DrawHighlightedPaletteLabel(
                draw_list, ImVec2(label_x, cell_pos.y),
                ImVec2(cell_pos.x + cell_w, cell_pos.y + text_h + 2.0f),
                cmd.name, spans, cmd.enabled ? normal_col : disabled_col,
                highlight_col, highlight_bg);
          }

          TableNextColumn();
          gui::ColoredText(cmd.category.c_str(),
                           gui::ConvertColorToImVec4(theme.text_secondary));

          TableNextColumn();
          if (!cmd.enabled && !cmd.note.empty()) {
            gui::ColoredText(cmd.note.c_str(),
                             gui::ConvertColorToImVec4(theme.text_disabled));
          } else {
            gui::ScopedTabularFont tabular;
            gui::ColoredText(cmd.shortcut.c_str(),
                             gui::ConvertColorToImVec4(theme.text_secondary));
          }
        }
      }

      gui::LayoutHelpers::EndTableWithTheming();
    }

    // Status bar with tabular count & navigation hints
    Separator();
    {
      gui::ScopedTabularFont tabular;
      Text(tr("%s %d commands | Go to: room/map/msg <hex|#dec> | drawer: "
              "window: layout:"),
           ICON_MD_INFO, row_count);
    }
    SameLine();
    gui::ColoredText("| ↑↓ PgUp/PgDn Home/End | Enter=Run | Esc=Close",
                     gui::ConvertColorToImVec4(theme.text_disabled));
  }
  End();

  if (pending_callback) {
    ExecutePaletteCommand(pending_name, std::move(pending_callback));
  } else if (!show_palette || close_requested) {
    show_command_palette_ = false;
    if (!command_palette_prev_window_name_.empty() &&
        FindWindowByName(command_palette_prev_window_name_.c_str()) !=
            nullptr) {
      SetWindowFocus(command_palette_prev_window_name_.c_str());
    }
    command_palette_prev_window_name_.clear();
  }
}

void UICoordinator::DrawPanelFinder() {
  if (!show_panel_finder_)
    return;

  using namespace ImGui;
  const size_t session_id = window_manager_.GetActiveSessionId();

  // B6: Responsive modal sizing with dim overlay
  const ImGuiViewport* viewport = GetMainViewport();
  ImDrawList* bg_list = GetBackgroundDrawList();
  bg_list->AddRectFilled(viewport->WorkPos,
                         ImVec2(viewport->WorkPos.x + viewport->WorkSize.x,
                                viewport->WorkPos.y + viewport->WorkSize.y),
                         ImGui::GetColorU32(ImGuiCol_ModalWindowDimBg));

  const auto finder_bounds = ChromeLayoutSolver::ConstrainModalSize(
      IsCompactLayout()
          ? ImVec2(viewport->WorkSize.x * 0.95f, viewport->WorkSize.y * 0.70f)
          : ImVec2(600.0f, 420.0f),
      ImVec2(280.0f, 220.0f), viewport->WorkSize, 0.95f);
  SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                   ImVec2(0.5f, 0.3f));
  SetNextWindowSize(finder_bounds.initial_size, ImGuiCond_Appearing);
  SetNextWindowSizeConstraints(finder_bounds.min_size, finder_bounds.max_size);

  const ImGuiWindowFlags finder_flags =
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_NoSavedSettings;

  bool show = true;
  if (Begin(ICON_MD_DASHBOARD " Window Finder", &show, finder_flags)) {
    // Auto-focus search on open
    if (IsWindowAppearing()) {
      SetKeyboardFocusHere();
      panel_finder_selected_idx_ = 0;
    }

    SetNextItemWidth(-1);
    bool input_changed = InputTextWithHint(
        "##panel_finder_query", ICON_MD_SEARCH " Find window...",
        panel_finder_query_, IM_ARRAYSIZE(panel_finder_query_));

    if (input_changed) {
      panel_finder_selected_idx_ = 0;
    }

    Separator();

    // Build filtered + scored list
    struct WindowEntry {
      std::string card_id;
      std::string display_name;
      std::string icon;
      std::string category;
      bool visible;
      bool pinned;
      int score;
    };
    std::vector<WindowEntry> entries;

    std::string query(panel_finder_query_);

    // B2: Fuzzy scoring via CommandPalette::FuzzyScore
    for (const auto& card_id :
         window_manager_.GetWindowsInSession(session_id)) {
      const auto* desc =
          window_manager_.GetWindowDescriptor(session_id, card_id);
      if (!desc) {
        continue;
      }
      int score = 0;
      if (!query.empty()) {
        score = CommandPalette::FuzzyScore(desc->display_name, query) +
                CommandPalette::FuzzyScore(desc->category, query) / 2;
        if (score <= 0)
          continue;
      }

      bool vis = desc->visibility_flag ? *desc->visibility_flag : false;
      bool pin = window_manager_.IsWindowPinned(session_id, card_id);
      entries.push_back({card_id, desc->display_name, desc->icon,
                         desc->category, vis, pin, score});
    }

    // B3: MRU + fuzzy sort
    if (query.empty()) {
      // Empty query: pinned first, then MRU order (higher time = more recent)
      std::sort(
          entries.begin(), entries.end(),
          [this](const WindowEntry& lhs, const WindowEntry& rhs) {
            if (lhs.pinned != rhs.pinned)
              return lhs.pinned > rhs.pinned;
            uint64_t lhs_t = window_manager_.GetWindowMRUTime(lhs.card_id);
            uint64_t rhs_t = window_manager_.GetWindowMRUTime(rhs.card_id);
            if (lhs_t != rhs_t)
              return lhs_t > rhs_t;
            return lhs.display_name < rhs.display_name;
          });
    } else {
      // With query: sort by score descending, pinned tiebreaker
      std::sort(entries.begin(), entries.end(),
                [](const WindowEntry& lhs, const WindowEntry& rhs) {
                  if (lhs.score != rhs.score)
                    return lhs.score > rhs.score;
                  if (lhs.pinned != rhs.pinned)
                    return lhs.pinned > rhs.pinned;
                  return lhs.display_name < rhs.display_name;
                });
    }

    // Keyboard navigation
    if (IsKeyPressed(ImGuiKey_DownArrow) &&
        panel_finder_selected_idx_ < static_cast<int>(entries.size()) - 1) {
      panel_finder_selected_idx_++;
    }
    if (IsKeyPressed(ImGuiKey_UpArrow) && panel_finder_selected_idx_ > 0) {
      panel_finder_selected_idx_--;
    }
    bool enter_pressed = IsKeyPressed(ImGuiKey_Enter);

    // B5: Touch-aware item sizing
    const bool is_touch = gui::LayoutHelpers::IsTouchDevice();
    std::optional<gui::StyleVarGuard> touch_spacing_guard;
    if (is_touch) {
      touch_spacing_guard.emplace(ImGuiStyleVar_ItemSpacing,
                                  ImVec2(GetStyle().ItemSpacing.x, 10.0f));
    }

    // Draw panel list
    BeginChild("##PanelFinderList");
    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
      const auto& entry = entries[i];
      bool is_selected = (i == panel_finder_selected_idx_);

      // B4: Visibility indicator icon
      const char* vis_icon =
          entry.visible ? ICON_MD_VISIBILITY : ICON_MD_VISIBILITY_OFF;

      // Dim hidden panels
      std::optional<gui::StyleColorGuard> dim_guard;
      if (!entry.visible) {
        ImVec4 dimmed = GetStyleColorVec4(ImGuiCol_Text);
        dimmed.w *= 0.5f;
        dim_guard.emplace(ImGuiCol_Text, dimmed);
      }

      std::string label =
          absl::StrFormat("%s %s  %s", vis_icon, entry.icon.c_str(),
                          entry.display_name.c_str());

      // Touch: ensure selectable meets 44px minimum height
      float item_h =
          is_touch ? std::max(GetTextLineHeightWithSpacing(), 44.0f) : 0.0f;

      {
        gui::IdScope card_scope(entry.card_id.c_str());
        if (Selectable(label.c_str(), is_selected, ImGuiSelectableFlags_None,
                       ImVec2(0, item_h))) {
          window_manager_.OpenWindow(session_id, entry.card_id);
          window_manager_.MarkWindowRecentlyUsed(entry.card_id);
          show_panel_finder_ = false;
        }
        // Show category badge on the same line
        SameLine(GetContentRegionAvail().x - 80);
        TextDisabled("%s", entry.category.c_str());
        if (entry.pinned) {
          SameLine();
          TextDisabled(ICON_MD_PUSH_PIN);
        }
      }

      // Enter to activate selected
      if (is_selected && enter_pressed) {
        window_manager_.OpenWindow(session_id, entry.card_id);
        window_manager_.MarkWindowRecentlyUsed(entry.card_id);
        show_panel_finder_ = false;
      }

      // Scroll selected into view
      if (is_selected && (IsKeyPressed(ImGuiKey_DownArrow) ||
                          IsKeyPressed(ImGuiKey_UpArrow))) {
        SetScrollHereY();
      }
    }
    EndChild();
  }
  End();

  // Escape or close button
  if (!show || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    show_panel_finder_ = false;
    panel_finder_query_[0] = '\0';
  }
}

void UICoordinator::DrawShortcutsBrowser() {
  if (!show_shortcuts_browser_) {
    return;
  }

  using namespace ImGui;
  const ImGuiViewport* viewport = GetMainViewport();
  const auto shortcut_bounds = ChromeLayoutSolver::ConstrainModalSize(
      IsCompactLayout()
          ? ImVec2(viewport->WorkSize.x * 0.95f, viewport->WorkSize.y * 0.80f)
          : ImVec2(720.0f, 520.0f),
      ImVec2(280.0f, 240.0f), viewport->WorkSize, 0.95f);
  SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing,
                   ImVec2(0.5f, 0.5f));
  SetNextWindowSize(shortcut_bounds.initial_size, ImGuiCond_Appearing);
  SetNextWindowSizeConstraints(shortcut_bounds.min_size,
                               shortcut_bounds.max_size);

  bool show = true;
  if (Begin(absl::StrFormat("%s Keyboard Shortcuts", ICON_MD_KEYBOARD).c_str(),
            &show, ImGuiWindowFlags_NoCollapse)) {
    if (IsWindowAppearing()) {
      SetKeyboardFocusHere();
    }

    SetNextItemWidth(-180.0f);
    InputTextWithHint(
        "##shortcuts_query",
        ICON_MD_SEARCH " Filter by name, keys, or group (File, Drawers, …)",
        shortcuts_browser_query_, IM_ARRAYSIZE(shortcuts_browser_query_));
    SameLine();
    if (Button(ICON_MD_TUNE " Edit bindings")) {
      show_shortcuts_browser_ = false;
      if (editor_manager_) {
        editor_manager_->SwitchToEditor(EditorType::kSettings);
      }
    }

    static bool current_editor_only = true;
    Editor* active_editor =
        editor_manager_ ? editor_manager_->GetCurrentEditor() : nullptr;
    if (active_editor != nullptr) {
      Checkbox("Current editor + global only", &current_editor_only);
    }

    Separator();

    std::string query = shortcuts_browser_query_;
    std::transform(query.begin(), query.end(), query.begin(), ::tolower);
    const bool show_keypad = query.find("keypad") != std::string::npos;

    std::map<std::string, std::vector<const Shortcut*>> grouped;
    static const char* kGroupOrder[] = {"Editor",  "File",    "Edit",  "View",
                                        "Drawers", "Windows", "Tools", "Layout",
                                        "Help",    "Other"};

    auto format_shortcut_label = [](std::string_view raw) -> std::string {
      // Turn dotted internal IDs like "dungeon.zoom_in" or "graphics.tool.pencil"
      // into readable labels while leaving human-readable names untouched.
      const size_t first_dot = raw.find('.');
      if (first_dot == std::string_view::npos) {
        return std::string(raw);
      }
      std::string out(raw.substr(first_dot + 1));
      for (char& ch : out) {
        if (ch == '_' || ch == '.') {
          ch = ' ';
        }
      }
      if (!out.empty()) {
        out[0] =
            static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
      }
      return out;
    };

    for (const auto& [name, shortcut] : shortcut_manager_.GetShortcuts()) {
      if (!show_keypad && (absl::EndsWith(name, "_keypad") ||
                           absl::EndsWith(name, "_backspace"))) {
        continue;
      }
      if (name == "Keyboard Shortcuts (Alt)") {
        continue;
      }
      if (active_editor != nullptr && current_editor_only &&
          shortcut.editor_type.has_value() &&
          *shortcut.editor_type != active_editor->type()) {
        continue;
      }
      const std::string group = InferShortcutGroup(name);
      const std::string keys = PrintShortcut(shortcut.keys);
      const std::string label = format_shortcut_label(shortcut.name);
      if (!query.empty()) {
        std::string hay = absl::AsciiStrToLower(
            absl::StrCat(label, " ", name, " ", keys, " ", group));
        if (hay.find(query) == std::string::npos) {
          continue;
        }
      }
      grouped[group].push_back(&shortcut);
    }

    BeginChild("##ShortcutsBrowserList",
               ImVec2(0, -GetFrameHeightWithSpacing()));
    for (const char* group_name : kGroupOrder) {
      auto it = grouped.find(group_name);
      if (it == grouped.end() || it->second.empty()) {
        continue;
      }
      if (!TreeNodeEx(group_name, ImGuiTreeNodeFlags_DefaultOpen)) {
        continue;
      }
      if (BeginTable(
              absl::StrFormat("##sc_%s", group_name).c_str(), 2,
              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.65f);
        TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch, 0.35f);
        for (const Shortcut* sc : it->second) {
          TableNextRow();
          TableNextColumn();
          const std::string display = format_shortcut_label(sc->name);
          const std::string row_id =
              absl::StrFormat("%s##sc_%s", display, sc->name);
          if (Selectable(row_id.c_str(), false,
                         ImGuiSelectableFlags_SpanAllColumns)) {
            if (sc->callback) {
              sc->callback();
              show_shortcuts_browser_ = false;
            }
          }
          TableNextColumn();
          const std::string keys = PrintShortcut(sc->keys);
          TextDisabled("%s", keys.empty() ? "—" : keys.c_str());
        }
        EndTable();
      }
      TreePop();
    }
    EndChild();

    Separator();
#if defined(__APPLE__)
    TextDisabled(
        "%s Tip: Command Palette (Cmd+Shift+P) jumps via room / map / sheet / "
        "sprite / msg",
        ICON_MD_INFO);
#else
    TextDisabled(
        "%s Tip: Command Palette (Ctrl+Shift+P) jumps via room / map / sheet / "
        "sprite / msg",
        ICON_MD_INFO);
#endif
  }
  End();

  if (!show || IsKeyPressed(ImGuiKey_Escape)) {
    show_shortcuts_browser_ = false;
    shortcuts_browser_query_[0] = '\0';
  }
}

void UICoordinator::RegisterWorkspacePaletteCommands(size_t session_id) {
  if (can_show_main_workspace_ && show_main_workspace_ &&
      can_show_main_workspace_()) {
    command_palette_.AddCommand(
        "Show Main Workspace", CommandCategory::kView,
        "Focus the main editor window on the current Space", "", [this]() {
          if (can_show_main_workspace_ && show_main_workspace_ &&
              can_show_main_workspace_()) {
            show_main_workspace_();
          }
        });
  }

  const auto active_dungeon = [this, session_id]() -> DungeonEditorV2* {
    if (!editor_manager_ ||
        editor_manager_->GetCurrentSessionId() != session_id) {
      return nullptr;
    }
    const auto* editors = editor_manager_->GetCurrentEditorSet();
    if (!editors) {
      return nullptr;
    }
    auto* dungeon = static_cast<DungeonEditorV2*>(
        editors->GetExistingEditor(EditorType::kDungeon));
    return dungeon && dungeon->IsRomLoaded() ? dungeon : nullptr;
  };
  const auto* dungeon = active_dungeon();
  if (!dungeon) {
    return;
  }

  const auto reveal_workbench = [this, active_dungeon,
                                 session_id]() -> DungeonEditorV2* {
    auto* dungeon = active_dungeon();
    if (!dungeon) {
      return nullptr;
    }
    constexpr char kWorkbench[] = "dungeon.workbench";
    // Project views and pinned windows are already drawn across editor
    // categories. Preserve the active editor when the workbench is one of them.
    if (window_manager_.GetActiveCategory() != "Dungeon" &&
        !window_manager_.IsProjectViewWindow(session_id, kWorkbench) &&
        !window_manager_.IsWindowPinned(session_id, kWorkbench)) {
      editor_manager_->SwitchToEditor(EditorType::kDungeon);
    }
    WindowHost host(&window_manager_);
    const bool opened = ImGui::GetCurrentContext()
                            ? host.OpenAndFocusWindow(session_id, kWorkbench)
                            : host.OpenWindow(session_id, kWorkbench);
    return opened ? dungeon : nullptr;
  };

  command_palette_.AddCommand(
      "Show Current Dungeon Room", CommandCategory::kView,
      "Focus the current room in Dungeon Workbench", "",
      [reveal_workbench]() { (void)reveal_workbench(); });
  if (!dungeon->proposal_review_path().empty()) {
    command_palette_.AddCommand(
        "Show Dungeon Proposal Preview", CommandCategory::kView,
        "Open the preview for the currently loaded room proposal", "",
        [reveal_workbench]() {
          if (auto* dungeon = reveal_workbench()) {
            dungeon->RevealLoadedProposal();
          }
        });
  }
}

void UICoordinator::InitializeCommandPalette(size_t session_id) {
  command_palette_.Clear();
  RefreshWorkflowActions();
  RegisterWorkspacePaletteCommands(session_id);

  // Register panel commands
  command_palette_.RegisterProvider(
      std::make_unique<PanelCommandsProvider>(&window_manager_, session_id));
  command_palette_.RegisterProvider(
      std::make_unique<WorkflowCommandsProvider>(&window_manager_, session_id));
  if (editor_manager_) {
    command_palette_.RegisterProvider(std::make_unique<SidebarCommandsProvider>(
        &window_manager_, &editor_manager_->user_settings(), session_id));

    if (auto* drawers = editor_manager_->right_drawer_manager()) {
      command_palette_.AddCommand(
          "Toggle Right Sidebar", CommandCategory::kView,
          "Open or close the last used right sidebar", "",
          [drawers]() { drawers->ToggleLastDrawer(); });
      command_palette_.AddCommand(
          "Check for Software Updates", CommandCategory::kView,
          "Open Software Update in the Project drawer", "", [this, drawers]() {
            if (auto* panel = editor_manager_->project_management_panel()) {
              panel->RefreshUpdateStatus(/*show_toast=*/false);
              panel->FocusSoftwareUpdateSection();
            }
            if (!drawers->IsDrawerActive(
                    RightDrawerManager::DrawerType::kProject)) {
              drawers->OpenDrawer(RightDrawerManager::DrawerType::kProject);
            }
          });
      const auto active_document_path = [this]() -> std::string {
        if (!editor_manager_) {
          return {};
        }
        if (auto* proj = editor_manager_->GetCurrentProject();
            proj != nullptr && proj->project_opened() &&
            !proj->filepath.empty()) {
          return proj->filepath;
        }
        if (auto* rom = editor_manager_->GetCurrentRom();
            rom != nullptr && rom->is_loaded() && !rom->filename().empty()) {
          return rom->filename();
        }
        return {};
      };
      command_palette_.AddCommand(
#if defined(__APPLE__)
          "Reveal in Finder",
#elif defined(_WIN32)
          "Show in Explorer",
#else
          "Show in File Manager",
#endif
          CommandCategory::kFile,
          "Reveal the active project or ROM file in the OS file manager", "",
          [this, active_document_path]() {
            const std::string path = active_document_path();
            if (const auto status = util::RevealInFileManager(path);
                !status.ok() && editor_manager_ &&
                editor_manager_->toast_manager()) {
              editor_manager_->toast_manager()->Show(
                  std::string(status.message()), ToastType::kWarning);
            }
          });
      command_palette_.AddCommand(
          "Copy Active File Path", CommandCategory::kFile,
          "Copy the active project or ROM file path to the clipboard", "",
          [this, active_document_path]() {
            const std::string path = active_document_path();
            if (path.empty()) {
              if (editor_manager_ && editor_manager_->toast_manager()) {
                editor_manager_->toast_manager()->Show(
                    "No open project or ROM path to copy", ToastType::kWarning);
              }
              return;
            }
            ImGui::SetClipboardText(path.c_str());
            if (editor_manager_ && editor_manager_->toast_manager()) {
              editor_manager_->toast_manager()->Show(
                  absl::StrFormat("Copied path: %s", path), ToastType::kInfo);
            }
          });
      command_palette_.AddCommand(
          "AI Agent: Ask About Current Editor", CommandCategory::kTools,
          "Open AI Agent Chat pre-seeded with the active editor snapshot and "
          "diagnostics",
          "", [this]() {
            if (!editor_manager_) {
              return;
            }
            auto* agent_ui = editor_manager_->GetAgentUiController();
            if (!agent_ui || !agent_ui->IsAvailable()) {
              if (auto* toasts = editor_manager_->toast_manager()) {
                toasts->Show("AI Agent UI is not enabled in this build",
                             ToastType::kWarning);
              }
              return;
            }
            std::string title = "Active Editor";
            std::string context;
            if (const auto* current = editor_manager_->GetCurrentEditor()) {
              const auto snap = current->BuildContextSnapshot();
              if (!snap.title.empty()) {
                title = snap.title;
              } else {
                title = EditorRegistry::GetEditorName(current->type());
              }
              context =
                  "Editor: " + EditorRegistry::GetEditorName(current->type()) +
                  "\n";
              if (!snap.title.empty()) {
                context += "Target: " + snap.title + "\n";
              }
              if (!snap.subtitle.empty()) {
                context += "Detail: " + snap.subtitle + "\n";
              }
              for (const auto& kv : snap.metadata) {
                if (!kv.value.empty()) {
                  context += "- " + kv.label + ": " + kv.value + "\n";
                }
              }
              for (const auto& kv : snap.counts) {
                if (!kv.value.empty()) {
                  context += "- " + kv.label + ": " + kv.value + "\n";
                }
              }
              for (const auto& diag : snap.diagnostics) {
                if (!diag.message.empty()) {
                  const char* sev =
                      diag.severity == EditorContextDiagnosticSeverity::kError
                          ? "ERROR"
                      : diag.severity ==
                              EditorContextDiagnosticSeverity::kWarning
                          ? "WARNING"
                          : "INFO";
                  context += absl::StrFormat("- [%s] %s\n", sev, diag.message);
                }
              }
            }
            const std::string prompt = absl::StrFormat(
                "Inspect %s based on the attached live editor context: "
                "summarize what is shown, highlight any anomalies or warnings, "
                "and suggest read-only z3ed checks.",
                title);
            agent_ui->SeedRunnerPrompt(title, context, prompt,
                                       /*open_drawer=*/true);
          });
      command_palette_.AddCommand(
          "AI Agent: Open Full Agent Desk", CommandCategory::kTools,
          "Open the full multi-panel AI Agent Desk workspace", "", [this]() {
            if (!editor_manager_) {
              return;
            }
            if (auto* agent_ui = editor_manager_->GetAgentUiController();
                agent_ui && agent_ui->IsAvailable()) {
              agent_ui->OpenFullDesk();
            } else if (auto* toasts = editor_manager_->toast_manager()) {
              toasts->Show("AI Agent UI is not enabled in this build",
                           ToastType::kWarning);
            }
          });
      command_palette_.AddCommand(
          "AI Agent: Send Tool Output to Chat", CommandCategory::kTools,
          "Attach the current Tool Output drawer contents to AI Agent Chat", "",
          [this, drawers]() {
            if (!drawers || !drawers->SendToolOutputToAgent()) {
              if (editor_manager_ && editor_manager_->toast_manager()) {
                editor_manager_->toast_manager()->Show(
                    "No Tool Output available to send to AI Agent",
                    ToastType::kWarning);
              }
            }
          });
      command_palette_.RegisterProvider(
          std::make_unique<DrawerCommandsProvider>(
              [drawers](int drawer_type) {
                drawers->ToggleDrawer(
                    static_cast<RightDrawerManager::DrawerType>(drawer_type));
              },
              [drawers]() { drawers->CycleToNextDrawer(); },
              [drawers]() { drawers->CycleToPreviousDrawer(); }));
    }
  }

  // Register editor switch commands
  command_palette_.RegisterProvider(std::make_unique<EditorCommandsProvider>(
      [this](const std::string& category) {
        auto type = EditorRegistry::GetEditorTypeFromCategory(category);
        if (type != EditorType::kSettings && editor_manager_) {
          editor_manager_->SwitchToEditor(type);
        }
      }));

  // Register layout/profile commands (includes layout: prefixes)
  if (editor_manager_) {
    command_palette_.RegisterProvider(
        std::make_unique<LayoutCommandsProvider>([this](const std::string& id) {
          if (!editor_manager_) {
            return;
          }
          if (absl::StartsWith(id, "profile:")) {
            editor_manager_->ApplyLayoutProfile(id.substr(8));
          } else if (id == "session:capture") {
            editor_manager_->CaptureTemporaryLayoutSnapshot();
          } else if (id == "session:restore") {
            editor_manager_->RestoreTemporaryLayoutSnapshot();
          } else if (id == "session:clear") {
            editor_manager_->ClearTemporaryLayoutSnapshot();
          } else {
            editor_manager_->ApplyLayoutPreset(id);
          }
        }));
  }

  // Register recent files commands
  command_palette_.RegisterProvider(
      std::make_unique<RecentFilesCommandsProvider>(
          [this](const std::string& filepath) {
            if (editor_manager_) {
              auto status = editor_manager_->OpenRomOrProject(filepath);
              if (!status.ok()) {
                toast_manager_.Show(
                    absl::StrFormat("Failed to open: %s", status.message()),
                    ToastType::kError);
              }
            }
          }));

  // Dungeon / overworld navigation helpers (jump by id/label). Typed go-to
  // queries ("room 4A", "map #27", "msg 1C") are parsed in DrawCommandPalette.
  command_palette_.RegisterProvider(
      std::make_unique<DungeonRoomCommandsProvider>(session_id));
  command_palette_.RegisterProvider(
      std::make_unique<OverworldMapCommandsProvider>(session_id));

  // ShortcutManager commands with live keybindings. Registered through the
  // palette so search, dedupe and usage history treat them like any entry.
  command_palette_.RegisterProvider(
      std::make_unique<ShortcutCommandsProvider>(&shortcut_manager_));

  // Welcome-screen-scoped commands: per-entry pin/remove, undo, template
  // creation, and visibility toggles. Recent-entry iteration pulls from the
  // same model the welcome screen renders, so the palette and the cards stay
  // in sync without a separate refresh path. We rebuild these whenever
  // RefreshCommandPalette() is invoked after recents mutate.
  if (welcome_screen_) {
    WelcomeCommandsProvider::Callbacks welcome_callbacks;
    welcome_callbacks.model = &welcome_screen_->recent_projects();
    welcome_callbacks.template_names = NewProjectDialog::TemplateNames();
    welcome_callbacks.remove = [this](const std::string& path) {
      if (!welcome_screen_)
        return;
      welcome_screen_->recent_projects().RemoveRecent(path);
      welcome_screen_->RefreshRecentProjects(/*force=*/true);
      toast_manager_.Show(
          absl::StrFormat("Removed %s from recents",
                          std::filesystem::path(path).filename().string()),
          ToastType::kInfo);
    };
    welcome_callbacks.toggle_pin = [this](const std::string& path) {
      if (!welcome_screen_)
        return;
      auto& model = welcome_screen_->recent_projects();
      bool currently_pinned = false;
      for (const auto& entry : model.entries()) {
        if (entry.filepath == path) {
          currently_pinned = entry.pinned;
          break;
        }
      }
      model.SetPinned(path, !currently_pinned);
      welcome_screen_->RefreshRecentProjects(/*force=*/true);
    };
    welcome_callbacks.undo_remove = [this]() {
      if (!welcome_screen_)
        return;
      if (!welcome_screen_->recent_projects().UndoLastRemoval()) {
        toast_manager_.Show("Nothing to undo — the last removal has expired.",
                            ToastType::kWarning);
        return;
      }
      welcome_screen_->RefreshRecentProjects(/*force=*/true);
    };
    welcome_callbacks.clear_recents = [this]() {
      if (!welcome_screen_)
        return;
      welcome_screen_->recent_projects().ClearAll();
      welcome_screen_->RefreshRecentProjects(/*force=*/true);
    };
    welcome_callbacks.create_from_template =
        [this](const std::string& template_name) {
          new_project_dialog_.Open(template_name);
        };
    welcome_callbacks.dismiss_welcome = [this]() {
      welcome_screen_manually_closed_ = true;
      if (current_startup_surface_ == StartupSurface::kWelcome) {
        SetStartupSurface(StartupSurface::kDashboard);
      }
    };
    welcome_callbacks.show_welcome = [this]() {
      welcome_screen_manually_closed_ = false;
      SetStartupSurface(StartupSurface::kWelcome);
    };
    command_palette_.RegisterProvider(std::make_unique<WelcomeCommandsProvider>(
        std::move(welcome_callbacks)));
  }

  // Usage history lives in the palette across Clear()/refresh; read the
  // file once. Every execution saves it (ExecutePaletteCommand).
  if (!command_history_loaded_) {
    auto config_dir = util::PlatformPaths::GetConfigDirectory();
    if (config_dir.ok()) {
      std::filesystem::path history_file = *config_dir / "command_history.json";
      command_palette_.LoadHistory(history_file.string());
    }
    command_history_loaded_ = true;
  }

  command_palette_initialized_ = true;
}

void UICoordinator::RefreshWorkflowActions() {
  ContentRegistry::WorkflowActions::Clear();

  if (editor_manager_ && editor_manager_->GetCurrentProject() &&
      editor_manager_->GetCurrentProject()->project_opened()) {
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.project.build",
         .group = "Build & Run",
         .label = "Build Project",
         .description = "Run the active project's configured build command",
         .shortcut = "",
         .priority = 5,
         .callback = [this]() {
           if (editor_manager_) {
             editor_manager_->QueueBuildCurrentProject();
           }
         }});
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.project.run",
         .group = "Build & Run",
         .label = "Run Project Output",
         .description = "Open the active project's configured run target in a "
                        "test session",
         .shortcut = "",
         .priority = 10,
         .callback = [this]() {
           if (editor_manager_) {
             (void)editor_manager_->RunCurrentProject();
           }
         }});
  }

  // Raw ROM sessions only: a project keeps these flags in its project file.
  if (editor_manager_ && editor_manager_->GetCurrentRom() != nullptr &&
      editor_manager_->GetCurrentRom()->is_loaded() &&
      !(editor_manager_->GetCurrentProject() &&
        editor_manager_->GetCurrentProject()->project_opened())) {
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.rom.load_options",
         .group = "ROM",
         .label = "ROM Load Options…",
         .description = "Review the save options this ROM uses and whether "
                        "yaze remembers them for the file",
         .shortcut = "",
         .priority = 20,
         .callback = [this]() {
           if (editor_manager_) {
             editor_manager_->ShowRomLoadOptions();
           }
         }});
  }

#ifdef YAZE_WITH_GRPC
  auto* emu_backend = Application::Instance().GetEmulatorBackend();
  if (emu_backend) {
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.mesen.connect",
         .group = "Live Debugging",
         .label = "Connect Mesen2",
         .description =
             "Auto-discover and connect to the active Mesen2 backend",
         .shortcut = "",
         .priority = 10,
         .callback = [this]() {
           auto* backend = Application::Instance().GetEmulatorBackend();
           if (backend) {
             toast_manager_.Show("Mesen2 connection attempt queued",
                                 ToastType::kInfo);
           }
         }});
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.mesen.step_over",
         .group = "Live Debugging",
         .label = "Mesen2 Step Over",
         .description = "Execute one instruction without entering subroutines",
         .shortcut = "F10",
         .priority = 20,
         .callback = [emu_backend]() { emu_backend->StepOver(); }});
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.mesen.step_out",
         .group = "Live Debugging",
         .label = "Mesen2 Step Out",
         .description = "Run until return from the current subroutine",
         .shortcut = "Shift+F11",
         .priority = 30,
         .callback = [emu_backend]() { emu_backend->StepOut(); }});
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.mesen.overlay_on",
         .group = "Live Debugging",
         .label = "Enable Collision Overlay",
         .description = "Show collision overlays in the active Mesen2 backend",
         .shortcut = "",
         .priority = 40,
         .callback = [emu_backend]() {
           emu_backend->SetCollisionOverlay(true);
         }});
    ContentRegistry::WorkflowActions::Register(
        {.id = "workflow.mesen.overlay_off",
         .group = "Live Debugging",
         .label = "Disable Collision Overlay",
         .description = "Hide collision overlays in the active Mesen2 backend",
         .shortcut = "",
         .priority = 50,
         .callback = [emu_backend]() {
           emu_backend->SetCollisionOverlay(false);
         }});
  }
#endif

#ifdef YAZE_BUILD_AGENT_UI
  auto reveal_review_boards = [this]() -> ReviewBoardsView* {
    const size_t sid = session_coordinator_.GetActiveSessionId();
    if (window_manager_.GetWindowContent(sid, "agent.review_boards") ==
        nullptr) {
      window_manager_.RegisterRegistryWindowContentsForSession(sid);
    }
    if (!editor_manager_ || !editor_manager_->GetCurrentRom()) {
      welcome_screen_manually_closed_ = true;
      if (current_startup_surface_ == StartupSurface::kWelcome) {
        SetStartupSurface(StartupSurface::kDashboard);
      }
      window_manager_.SetActiveCategory("Agent", /*notify=*/false);
    }
    window_manager_.OpenWindowFloating(sid, "agent.review_boards");
    return dynamic_cast<ReviewBoardsView*>(
        window_manager_.GetWindowContent(sid, "agent.review_boards"));
  };

  ContentRegistry::WorkflowActions::Register(
      {.id = "workflow.review_boards.next_waiting",
       .group = i18n::tr("Review Boards"),
       .label = i18n::tr("Next waiting"),
       .description = i18n::tr(
           "Open Review Boards and jump to the next board waiting on you"),
       .shortcut = "",
       .priority = 10,
       .callback = [reveal_review_boards]() {
         if (auto* view = reveal_review_boards()) {
           view->SelectNextWaiting();
         }
       }});
  ContentRegistry::WorkflowActions::Register(
      {.id = "workflow.review_boards.refresh",
       .group = i18n::tr("Review Boards"),
       .label = i18n::tr("Refresh"),
       .description = i18n::tr("Rescan the Review Boards folder"),
       .shortcut = "",
       .priority = 20,
       .callback = [this, reveal_review_boards]() {
         if (auto* view = reveal_review_boards()) {
           view->ForceRefresh();
           toast_manager_.Show(i18n::tr("Refreshed Review Boards"),
                               ToastType::kInfo);
         }
       }});
#endif
}

void UICoordinator::RefreshCommandPalette(size_t session_id) {
  InitializeCommandPalette(session_id);
}

void UICoordinator::DrawGlobalSearch() {
  if (!show_global_search_)
    return;

  const ImGuiViewport* search_viewport = ImGui::GetMainViewport();
  ImVec2 search_work_pos =
      search_viewport ? search_viewport->WorkPos : ImVec2(0.0f, 0.0f);
  ImVec2 search_work_size =
      search_viewport ? search_viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
    if (ImGuiContext* ctx = ImGui::GetCurrentContext();
        ctx != nullptr && ctx->NavWindow != nullptr &&
        ctx->NavWindow->Viewport != nullptr &&
        ctx->NavWindow->Viewport != search_viewport) {
      const ImVec2 nav_center = ctx->NavWindow->Viewport->GetCenter();
      for (const auto& mon : ImGui::GetPlatformIO().Monitors) {
        if (mon.WorkSize.x > 1.0f && mon.WorkSize.y > 1.0f &&
            nav_center.x >= mon.WorkPos.x &&
            nav_center.x <= mon.WorkPos.x + mon.WorkSize.x &&
            nav_center.y >= mon.WorkPos.y &&
            nav_center.y <= mon.WorkPos.y + mon.WorkSize.y) {
          search_work_pos = mon.WorkPos;
          search_work_size = mon.WorkSize;
          break;
        }
      }
    }
  }
  const auto search_bounds = ChromeLayoutSolver::ConstrainModalSize(
      ImVec2(800.0f, 600.0f), ImVec2(280.0f, 240.0f), search_work_size, 0.95f);
  ImGui::SetNextWindowPos(ImVec2(search_work_pos.x + search_work_size.x * 0.5f,
                                 search_work_pos.y + search_work_size.y * 0.5f),
                          ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(search_bounds.initial_size, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(search_bounds.min_size,
                                      search_bounds.max_size);

  bool show_search = true;
  if (ImGui::Begin(
          absl::StrFormat("%s Global Search", ICON_MD_MANAGE_SEARCH).c_str(),
          &show_search, ImGuiWindowFlags_NoCollapse)) {
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      show_search = false;
    }
    // Enhanced search input with focus management
    ImGui::SetNextItemWidth(-100);
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }

    bool input_changed = ImGui::InputTextWithHint(
        "##global_query",
        absl::StrFormat("%s Search everything...", ICON_MD_SEARCH).c_str(),
        global_search_query_, IM_ARRAYSIZE(global_search_query_));

    ImGui::SameLine();
    if (ImGui::Button(absl::StrFormat("%s Clear", ICON_MD_CLEAR).c_str())) {
      global_search_query_[0] = '\0';
      input_changed = true;
    }

    ImGui::Separator();

    // Tabbed search results for better organization
    if (gui::BeginThemedTabBar("SearchResultTabs")) {
      // Recent Files Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Recent Files", ICON_MD_HISTORY).c_str())) {
        auto& manager = project::RecentFilesManager::GetInstance();
        auto recent_files = manager.GetRecentFiles();

        if (ImGui::BeginTable("RecentFilesTable", 3,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed,
                                  80.0f);
          ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed,
                                  100.0f);
          ImGui::TableHeadersRow();

          for (const auto& file : recent_files) {
            if (global_search_query_[0] != '\0' &&
                file.find(global_search_query_) == std::string::npos)
              continue;

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%s", util::GetFileName(file).c_str());

            ImGui::TableNextColumn();
            std::string ext = util::GetFileExtension(file);
            if (ext == "sfc" || ext == "smc") {
              ImGui::TextColored(gui::GetSuccessVec4(), tr("%s ROM"),
                                 ICON_MD_VIDEOGAME_ASSET);
            } else if (ext == "yaze") {
              ImGui::TextColored(
                  gui::ThemeManager::Get().GetCurrentTheme().info,
                  tr("%s Project"), ICON_MD_FOLDER);
            } else {
              ImGui::Text(tr("%s File"), ICON_MD_DESCRIPTION);
            }

            ImGui::TableNextColumn();
            gui::IdScope file_scope(file.c_str());
            if (ImGui::Button(tr("Open"))) {
              auto status = editor_manager_->OpenRomOrProject(file);
              if (!status.ok()) {
                toast_manager_.Show(
                    absl::StrCat("Failed to open: ", status.message()),
                    ToastType::kError);
              }
              SetGlobalSearchVisible(false);
            }
          }

          ImGui::EndTable();
        }
        ImGui::EndTabItem();
      }

      // Labels Tab (only if ROM is loaded)
      auto* current_rom = editor_manager_->GetCurrentRom();
      if (current_rom && current_rom->resource_label()) {
        if (ImGui::BeginTabItem(
                absl::StrFormat("%s Labels", ICON_MD_LABEL).c_str())) {
          auto& labels = current_rom->resource_label()->labels_;

          if (ImGui::BeginTable("LabelsTable", 3,
                                ImGuiTableFlags_ScrollY |
                                    ImGuiTableFlags_RowBg |
                                    ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed,
                                    100.0f);
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch,
                                    0.4f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch,
                                    0.6f);
            ImGui::TableHeadersRow();

            for (const auto& type_pair : labels) {
              for (const auto& kv : type_pair.second) {
                if (global_search_query_[0] != '\0' &&
                    kv.first.find(global_search_query_) == std::string::npos &&
                    kv.second.find(global_search_query_) == std::string::npos)
                  continue;

                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%s", type_pair.first.c_str());

                ImGui::TableNextColumn();
                if (ImGui::Selectable(kv.first.c_str(), false,
                                      ImGuiSelectableFlags_SpanAllColumns)) {
                  // Future: navigate to related editor/location
                }

                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", kv.second.c_str());
              }
            }

            ImGui::EndTable();
          }
          ImGui::EndTabItem();
        }
      }

      // Sessions Tab
      if (session_coordinator_.GetActiveSessionCount() > 1) {
        if (ImGui::BeginTabItem(
                absl::StrFormat("%s Sessions", ICON_MD_TAB).c_str())) {
          ImGui::Text(tr("Search and switch between active sessions:"));

          for (size_t i = 0; i < session_coordinator_.GetTotalSessionCount();
               ++i) {
            std::string session_info =
                session_coordinator_.GetSessionDisplayName(i);
            if (session_info == "[CLOSED SESSION]")
              continue;

            if (global_search_query_[0] != '\0' &&
                session_info.find(global_search_query_) == std::string::npos)
              continue;

            bool is_current =
                (i == session_coordinator_.GetActiveSessionIndex());
            std::optional<gui::StyleColorGuard> current_guard;
            if (is_current) {
              current_guard.emplace(ImGuiCol_Text, gui::GetSuccessVec4());
            }

            if (ImGui::Selectable(absl::StrFormat("%s %s %s", ICON_MD_TAB,
                                                  session_info.c_str(),
                                                  is_current ? "(Current)" : "")
                                      .c_str())) {
              if (!is_current) {
                editor_manager_->RequestSwitchToSession(i);
                SetGlobalSearchVisible(false);
              }
            }
          }
          ImGui::EndTabItem();
        }
      }

      gui::EndThemedTabBar();
    }

    // Status bar
    ImGui::Separator();
    ImGui::Text(tr("%s Global search across all YAZE data"), ICON_MD_INFO);
  }
  ImGui::End();

  // Update visibility state
  if (!show_search) {
    SetGlobalSearchVisible(false);
  }
}

// ============================================================================
// Startup Surface Management (Single Source of Truth)
// ============================================================================

void UICoordinator::SetStartupSurface(StartupSurface surface) {
  // Automatic moves to the dashboard (after a ROM or project load, or when
  // the welcome screen closes) obey the same rule as
  // SetEditorSelectionVisible(true): no picker when it is suppressed or an
  // editor is already open. Ctrl+E uses ShowEditorSelection() instead.
  if (surface == StartupSurface::kDashboard && !ShouldShowDashboard()) {
    surface = StartupSurface::kEditor;
  }
  StartupSurface old_surface = current_startup_surface_;
  current_startup_surface_ = surface;

  // Log state transitions for debugging
  const char* surface_names[] = {"Welcome", "Dashboard", "Editor"};
  LOG_INFO("UICoordinator", "Startup surface: %s -> %s",
           surface_names[static_cast<int>(old_surface)],
           surface_names[static_cast<int>(surface)]);

  // Update dependent visibility flags
  switch (surface) {
    case StartupSurface::kWelcome:
      show_welcome_screen_ = true;
      show_editor_selection_ = false;  // Dashboard hidden
      // Activity Bar will be hidden (checked via ShouldShowActivityBar)
      break;
    case StartupSurface::kDashboard:
      show_welcome_screen_ = false;
      show_editor_selection_ = true;  // Dashboard shown
      break;
    case StartupSurface::kEditor:
      show_welcome_screen_ = false;
      show_editor_selection_ = false;  // Dashboard hidden
      break;
  }
}

bool UICoordinator::IsEditorSelectionVisible() const {
  return show_editor_selection_ &&
         !(editor_manager_ && editor_manager_->IsRomLoadOptionsOpen());
}

bool UICoordinator::ShouldShowWelcome() const {
  // A loaded ROM still awaits its options decision. Keep startup surfaces
  // behind that owner, including explicit startup visibility preferences.
  if (editor_manager_ && editor_manager_->IsRomLoadOptionsOpen()) {
    return false;
  }
  // Respect CLI overrides
  if (welcome_behavior_override_ == StartupVisibility::kHide) {
    return false;
  }
  if (welcome_behavior_override_ == StartupVisibility::kShow) {
    return true;
  }

  // Default: show welcome only when in welcome state and not manually closed
  return current_startup_surface_ == StartupSurface::kWelcome &&
         !welcome_screen_manually_closed_;
}

bool UICoordinator::ShouldShowDashboard() const {
  // Confirm/cancel invokes ShowPostLoadSurface after the pending owner closes.
  // Opening a ROM is not yet permission to cover its load-options dialog.
  if (editor_manager_ && editor_manager_->IsRomLoadOptionsOpen()) {
    return false;
  }
  // Consulted by SetEditorSelectionVisible, the choke point every automatic
  // entry into the dashboard passes through.
  //
  // This used to also require current_startup_surface_ == kDashboard, and
  // nothing called it at all — so --startup_dashboard=hide did nothing while
  // its sibling --startup_welcome worked, because ShouldShowWelcome() IS
  // consulted. The surface test is dropped on purpose: by the time a ROM
  // finishes loading the surface has already advanced past kDashboard, so
  // keying on it would suppress the very chooser the flag exists to govern.
  if (dashboard_behavior_override_ == StartupVisibility::kHide) {
    return false;
  }
  if (dashboard_behavior_override_ == StartupVisibility::kShow) {
    return true;
  }
  // Auto: the picker is for choosing a first editor. Do not cover one that
  // is already open (for example, File > Open while the Dungeon editor is up).
  return !(editor_manager_ && editor_manager_->HasOpenEditor());
}

bool UICoordinator::ShouldShowActivityBar() const {
  // Compact viewports (< 620pt on any platform: Slide Over, yabai 1/3 tile)
  // hide the 48px rail and expose category/editor navigation in the menu.
  if (IsCompactLayout()) {
    return false;
  }

  // Activity Bar hidden on cold start (welcome screen)
  // Only show after ROM is loaded
  if (current_startup_surface_ == StartupSurface::kWelcome) {
    return false;
  }

  // Check if ROM is actually loaded
  if (editor_manager_) {
    auto* current_rom = editor_manager_->GetCurrentRom();
    if (!current_rom || !current_rom->is_loaded()) {
      return false;
    }
  }

  return true;
}

}  // namespace editor
}  // namespace yaze
