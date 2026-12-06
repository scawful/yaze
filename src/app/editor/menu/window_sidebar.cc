#include "app/editor/menu/window_sidebar.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/menu/activity_bar.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/color.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace editor {

namespace {

std::string LowercaseCopy(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(::tolower(c)); });
  return value;
}

bool MatchesWindowSearch(const std::string& query,
                         const WindowDescriptor& window) {
  return WindowSidebar::MatchesWindowSearch(
      query, window.display_name, window.card_id, window.shortcut_hint);
}

bool IsDungeonRoomWindow(const std::string& window_id) {
  constexpr char kPrefix[] = "dungeon.room_";
  constexpr size_t kPrefixLength = sizeof(kPrefix) - 1;
  if (window_id.rfind(kPrefix, 0) != 0 || window_id.size() <= kPrefixLength) {
    return false;
  }
  // DungeonEditorV2 registers dynamic room windows with a decimal room number.
  // Other room_* IDs, such as room_graphics and room_tags, are standalone tools.
  return std::all_of(window_id.begin() + kPrefixLength, window_id.end(),
                     [](char ch) { return ch >= '0' && ch <= '9'; });
}

bool IsDungeonPanelModeWindow(const std::string& window_id) {
  return WindowSidebar::IsDungeonWindowModeTarget(window_id);
}

}  // namespace

WindowSidebar::WindowSidebar(
    WorkspaceWindowManager& window_manager,
    std::function<bool()> is_dungeon_workbench_mode,
    std::function<void(bool)> set_dungeon_workflow_mode,
    std::function<float()> get_bottom_reserved_height,
    std::function<EditorContextSnapshot(const std::string&)> context_provider)
    : window_manager_(window_manager),
      is_dungeon_workbench_mode_(std::move(is_dungeon_workbench_mode)),
      set_dungeon_workflow_mode_(std::move(set_dungeon_workflow_mode)),
      get_bottom_reserved_height_(std::move(get_bottom_reserved_height)),
      context_provider_(std::move(context_provider)) {}

bool WindowSidebar::HasRenderableContext(
    const EditorContextSnapshot& snapshot) {
  return !snapshot.subtitle.empty() || !snapshot.metadata.empty() ||
         !snapshot.counts.empty() || !snapshot.diagnostics.empty() ||
         !snapshot.actions.empty() || snapshot.has_pending_changes ||
         snapshot.experiment.experimental;
}

void WindowSidebar::DispatchContextAction(size_t session_id,
                                          const EditorContextAction& action) {
  if (!action.enabled || action.target.empty()) {
    return;
  }
  if (action.kind != EditorContextActionKind::kOpenWindow) {
    return;
  }
  if (!window_manager_.OpenWindow(session_id, action.target)) {
    return;
  }
  window_manager_.MarkWindowRecentlyUsed(action.target);
  if (const auto* descriptor =
          window_manager_.GetWindowDescriptor(session_id, action.target)) {
    window_manager_.TriggerWindowClicked(descriptor->category);
    const std::string window_name =
        window_manager_.GetWorkspaceWindowName(*descriptor);
    if (!window_name.empty()) {
      ImGui::SetWindowFocus(window_name.c_str());
    }
  }
}

void WindowSidebar::DrawEditorContext(size_t session_id,
                                      const std::string& category,
                                      const EditorContextSnapshot& snapshot) {
  if (!HasRenderableContext(snapshot)) {
    return;
  }

  gui::IdScope context_id(category.c_str());
  ImGui::SeparatorText(tr("Context"));
  if (!snapshot.title.empty())
    ImGui::TextWrapped("%s", snapshot.title.c_str());
  if (snapshot.experiment.experimental) {
    const std::string label =
        "Experimental · " + snapshot.experiment.save_posture;
    gui::ColoredText(label.c_str(), gui::GetWarningVec4());
  }
  if (snapshot.has_pending_changes)
    gui::ColoredText(snapshot.pending_label.empty()
                         ? "Pending changes"
                         : snapshot.pending_label.c_str(),
                     gui::GetWarningVec4());
  for (const auto& diagnostic : snapshot.diagnostics) {
    if (diagnostic.severity == EditorContextDiagnosticSeverity::kInfo)
      continue;
    ImGui::TextWrapped("%s", diagnostic.message.c_str());
  }
  if (ImGui::Button(tr("Context details")))
    context_details_category_ = category;
}

void WindowSidebar::DrawContextDetailsWindow(size_t session_id) {
  if (context_details_category_.empty())
    return;
  const EditorContextSnapshot snapshot =
      context_provider_ ? context_provider_(context_details_category_)
                        : EditorContextSnapshot{};
  if (!HasRenderableContext(snapshot)) {
    context_details_category_.clear();
    return;
  }
  bool open = true;
  const ImGuiViewport* details_viewport = ImGui::GetMainViewport();
  const ImVec2 details_work_size =
      details_viewport ? details_viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const auto details_bounds = ChromeLayoutSolver::ConstrainModalSize(
      ImVec2(520.0f, 480.0f), ImVec2(260.0f, 240.0f), details_work_size, 0.95f);
  ImGui::SetNextWindowSize(details_bounds.initial_size, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(details_bounds.min_size,
                                      details_bounds.max_size);
  const std::string title =
      context_details_category_ + " Context###EditorContextDetails";
  if (ImGui::Begin(title.c_str(), &open))
    DrawEditorContextDetails(session_id, snapshot);
  ImGui::End();
  if (!open)
    context_details_category_.clear();
}

void WindowSidebar::DrawEditorContextDetails(
    size_t session_id, const EditorContextSnapshot& snapshot) {
  if (!snapshot.title.empty()) {
    ImGui::TextWrapped("%s", snapshot.title.c_str());
  }
  if (!snapshot.subtitle.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", snapshot.subtitle.c_str());
  }
  if (snapshot.experiment.experimental) {
    const std::string experiment_label =
        absl::StrFormat("Experimental · %s", snapshot.experiment.save_posture);
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ColoredText(experiment_label.c_str(), snapshot.experiment.acknowledged
                                                   ? gui::GetTextSecondaryVec4()
                                                   : gui::GetWarningVec4());
  }
  if (snapshot.has_pending_changes) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ColoredText(snapshot.pending_label.empty()
                         ? ICON_MD_EDIT " Pending changes"
                         : snapshot.pending_label.c_str(),
                     gui::GetWarningVec4());
  }

  const auto draw_values = [](const char* table_id,
                              const std::vector<EditorContextValue>& values) {
    if (values.empty()) {
      return;
    }
    if (ImGui::BeginTable(
            table_id, 2,
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
      ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
      for (const EditorContextValue& value : values) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", value.label.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", value.value.c_str());
      }
      ImGui::EndTable();
    }
  };

  if (!snapshot.metadata.empty()) {
    ImGui::SeparatorText(tr("Metadata"));
    draw_values("##ContextMetadata", snapshot.metadata);
  }
  if (!snapshot.counts.empty()) {
    ImGui::SeparatorText(tr("Contents"));
    draw_values("##ContextCounts", snapshot.counts);
  }

  if (!snapshot.diagnostics.empty()) {
    ImGui::SeparatorText(tr("Attention"));
    gui::TextWrapScope wrap_scope(0.0f);
    for (const EditorContextDiagnostic& diagnostic : snapshot.diagnostics) {
      switch (diagnostic.severity) {
        case EditorContextDiagnosticSeverity::kError:
          gui::ColoredTextF(gui::GetErrorVec4(), "%s %s", ICON_MD_ERROR,
                            diagnostic.message.c_str());
          break;
        case EditorContextDiagnosticSeverity::kWarning:
          gui::ColoredTextF(gui::GetWarningVec4(), "%s %s", ICON_MD_WARNING,
                            diagnostic.message.c_str());
          break;
        case EditorContextDiagnosticSeverity::kInfo:
        default:
          gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s %s", ICON_MD_INFO,
                            diagnostic.message.c_str());
          break;
      }
    }
  }

  if (!snapshot.actions.empty()) {
    ImGui::SeparatorText(tr("Quick Actions"));
    for (const EditorContextAction& action : snapshot.actions) {
      gui::IdScope action_id(action.id.c_str());
      {
        gui::DisabledScope disabled(!action.enabled);
        if (ImGui::Button(action.label.c_str(), ImVec2(-1.0f, 0.0f))) {
          DispatchContextAction(session_id, action);
        }
      }
      if (!action.enabled && !action.disabled_reason.empty() &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", action.disabled_reason.c_str());
      }
    }
  }
}

std::string WindowSidebar::FormatShortcutHint(const std::string& hint) {
  if (hint.empty()) {
    return {};
  }
  const std::vector<ImGuiKey> keys = ParseShortcut(hint);
  if (keys.empty()) {
    return hint;
  }
  const std::string formatted = PrintShortcut(keys);
  if (formatted.empty() || formatted.find('?') != std::string::npos) {
    return hint;
  }
  return formatted;
}

bool WindowSidebar::MatchesWindowSearch(const std::string& query,
                                        const std::string& display_name,
                                        const std::string& window_id,
                                        const std::string& shortcut_hint) {
  if (query.empty()) {
    return true;
  }

  const std::string search_str = LowercaseCopy(query);
  return LowercaseCopy(display_name).find(search_str) != std::string::npos ||
         LowercaseCopy(window_id).find(search_str) != std::string::npos ||
         LowercaseCopy(shortcut_hint).find(search_str) != std::string::npos;
}

bool WindowSidebar::IsDungeonWindowModeTarget(const std::string& window_id) {
  return window_id == "dungeon.room_selector" ||
         window_id == "dungeon.entrance_list" ||
         window_id == "dungeon.entrance_properties";
}

std::string WindowSidebar::SidebarSectionFor(
    const std::string& workflow_group) {
  if (workflow_group.empty() || workflow_group == "Windows") {
    return "Editors";
  }
  return workflow_group;
}

std::string WindowSidebar::SidebarSectionFor(const WindowDescriptor& window) {
  if (!window.workflow_group.empty() && window.workflow_group != "Windows") {
    return window.workflow_group;
  }
  // Dynamic per-room windows may omit workflow_group at registration time.
  if (IsDungeonRoomWindow(window.card_id)) {
    return "Rooms";
  }
  return SidebarSectionFor(window.workflow_group);
}

bool WindowSidebar::ShouldOmitWindowInSidebar(const std::string& window_id,
                                              bool dungeon_workbench_mode) {
  return dungeon_workbench_mode && IsDungeonWindowModeTarget(window_id);
}

void WindowSidebar::Draw(size_t session_id, const std::string& category,
                         std::function<bool()> has_rom) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const ImVec2 work_pos = viewport ? viewport->WorkPos : ImVec2(0.0f, 0.0f);
  const ImVec2 work_size =
      viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const float font_size =
      ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f
          ? ImGui::GetFontSize()
          : 13.0f;
  const float scaled_bar_width = ActivityBar::GetScaledBarWidth();
  const gui::ViewportLayoutState viewport_state =
      gui::ResolveActiveViewportLayoutState(work_size, font_size);
  const ChromeLayoutMetrics chrome =
      ChromeLayoutSolver::SolveWorkspaceChrome(ChromeLayoutInput{
          .viewport = viewport_state, .activity_bar_width = scaled_bar_width});
  const float bar_width = chrome.show_activity_bar ? scaled_bar_width : 0.0f;

  const auto side_bounds =
      WorkspaceWindowManager::GetSidePanelWidthBounds(work_size.x);
  float max_panel_width = std::max(160.0f, work_size.x - bar_width - 12.0f);
  const auto* right_drawer = ImGui::FindWindowByName("##RightPanel");
  if (right_drawer && right_drawer->Active && !chrome.side_panels_overlay) {
    const float min_canvas =
        ChromeLayoutSolver::DefaultMinCanvasWidth(viewport_state, font_size);
    const float docked_budget =
        work_size.x - bar_width - right_drawer->SizeFull.x - min_canvas;
    max_panel_width =
        std::min(max_panel_width,
                 std::max(std::min(side_bounds.min_width, max_panel_width),
                          docked_budget));
  }
  const float min_panel_width =
      std::min(side_bounds.min_width, max_panel_width);
  const float panel_width =
      std::clamp(window_manager_.GetActiveSidePanelWidth(work_size.x),
                 min_panel_width, max_panel_width);

  const float top_inset = gui::LayoutHelpers::GetTopInset();
  const auto safe_area = gui::LayoutHelpers::GetSafeAreaInsets();
  const float bottom_reserved =
      get_bottom_reserved_height_
          ? std::max(0.0f, get_bottom_reserved_height_())
          : 0.0f;
  const float panel_height = std::max(
      0.0f, work_size.y - top_inset - safe_area.bottom - bottom_reserved);

  gui::FixedPanel panel(
      "##SidePanel", ImVec2(work_pos.x + bar_width, work_pos.y + top_inset),
      ImVec2(panel_width, panel_height),
      {.bg = gui::ConvertColorToImVec4(theme.surface),
       .padding = gui::ScaledSize(10.0f, 10.0f),
       .border_size = 1.0f,
       .rounding = 0.0f},
      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar |
          ImGuiWindowFlags_NoScrollWithMouse);

  if (!panel) {
    return;
  }

  const ImVec2 chrome_icon_size = gui::IconSize::Small();
  const float header_row_start_x = ImGui::GetCursorPosX();
  const float header_row_avail = ImGui::GetContentRegionAvail().x;
  const std::string category_icon =
      WorkspaceWindowManager::GetCategoryIcon(category);
  const std::string header_title =
      category_icon.empty() ? category
                            : absl::StrFormat("%s %s", category_icon, category);
  {
    const float header_size = ImGui::GetStyle().FontSizeBase > 0.0f
                                  ? ImGui::GetStyle().FontSizeBase * 1.15f
                                  : 0.0f;
    gui::FontScope header_scope(ImGui::GetFont(), header_size);
    const float title_avail = std::max(
        1.0f, header_row_avail - chrome_icon_size.x - gui::ScaledPx(6.0f));
    const ImVec2 text_min = ImGui::GetCursorScreenPos();
    const ImVec2 text_max(text_min.x + title_avail,
                          text_min.y + ImGui::GetTextLineHeight());
    ImVec2 title_size = ImGui::CalcTextSize(header_title.c_str());
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), text_min, text_max,
                              text_max.x, header_title.c_str(), nullptr,
                              &title_size);
    ImGui::Dummy(ImVec2(std::min(title_size.x, title_avail),
                        ImGui::GetTextLineHeight()));
    if (title_size.x > title_avail && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", header_title.c_str());
    }
  }

  ImGui::SameLine(header_row_start_x +
                  std::max(0.0f, header_row_avail - chrome_icon_size.x));
  const std::string collapse_shortcut =
      shortcut_manager_
          ? shortcut_manager_->GetDisplayString("view.toggle_side_panel")
          : gui::FormatShortcut({ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiKey_E});
  const std::string collapse_tooltip =
      collapse_shortcut.empty()
          ? std::string("Collapse Sidebar")
          : absl::StrFormat("Collapse Sidebar (%s)", collapse_shortcut.c_str());
  if (gui::TransparentIconButton(ICON_MD_CHEVRON_LEFT, chrome_icon_size,
                                 collapse_tooltip.c_str(), false, ImVec4{},
                                 "window_sidebar", "collapse_side_panel")) {
    window_manager_.SetSidebarExpanded(false);
  }

  ImGui::Separator();
  ImGui::Spacing();

  const ImVec2 search_button_size = gui::IconSize::Small();
  const float standard_spacing =
      std::clamp(gui::LayoutHelpers::GetStandardSpacing(), 4.0f, 8.0f);
  const float compact_spacing = std::max(4.0f, standard_spacing * 0.75f);
  const float search_spacing = compact_spacing;

  auto read_dungeon_workbench_mode = [&]() -> bool {
    if (category != "Dungeon") {
      return false;
    }
    if (is_dungeon_workbench_mode_) {
      return is_dungeon_workbench_mode_();
    }
    return window_manager_.IsWindowOpen(session_id, "dungeon.workbench");
  };
  bool dungeon_workbench_mode = read_dungeon_workbench_mode();
  const bool rom_loaded = has_rom ? has_rom() : true;
  const bool disable_windows =
      !rom_loaded && ActivityBar::IsCategoryRomRequired(category);
  const bool bulk_actions_enabled =
      !disable_windows && !(category == "Dungeon" && dungeon_workbench_mode);
  const bool has_category_windows =
      !window_manager_.GetWindowsInCategory(session_id, category).empty();

  const float search_width = std::max(32.0f, ImGui::GetContentRegionAvail().x -
                                                 (search_button_size.x * 2.0f) -
                                                 (search_spacing * 2.0f));
  ImGui::SetNextItemWidth(search_width);
  ImGui::InputTextWithHint("##SidebarSearch", ICON_MD_SEARCH " Filter...",
                           sidebar_search_, sizeof(sidebar_search_));
  ImGui::SameLine(0.0f, search_spacing);
  const bool filter_empty = sidebar_search_[0] == '\0';
  {
    gui::DisabledScope disabled(filter_empty);
    if (gui::TransparentIconButton(ICON_MD_CLEAR, search_button_size,
                                   "Clear filter", false,
                                   gui::GetTextSecondaryVec4(),
                                   "window_sidebar", "clear_sidebar_filter")) {
      sidebar_search_[0] = '\0';
    }
  }
  ImGui::SameLine(0.0f, search_spacing);
  const bool actions_popup_open = ImGui::IsPopupOpen("##WindowSidebarActions");
  if (gui::TransparentIconButton(ICON_MD_MORE_HORIZ, search_button_size,
                                 "Window actions", actions_popup_open,
                                 actions_popup_open
                                     ? gui::GetPrimaryVec4()
                                     : gui::GetTextSecondaryVec4(),
                                 "window_sidebar", "open_sidebar_actions")) {
    ImGui::OpenPopup("##WindowSidebarActions");
  }
  if (ImGui::BeginPopup("##WindowSidebarActions")) {
    const auto category_windows =
        window_manager_.GetWindowsInCategory(session_id, category);
    int visible_windows = 0;
    int listed_windows = 0;
    bool has_popped_in_category = false;
    for (const auto& category_window : category_windows) {
      if (window_manager_.IsWindowPoppedOut(session_id,
                                            category_window.card_id)) {
        has_popped_in_category = true;
      }
      if (!category_window.IsListedInWindowBrowser()) {
        continue;
      }
      ++listed_windows;
      if (category_window.visibility_flag && *category_window.visibility_flag) {
        ++visible_windows;
      }
    }
    ImGui::TextDisabled(tr("%d of %zu visible"), visible_windows,
                        static_cast<size_t>(listed_windows));
    ImGui::Separator();
    const std::string browser_shortcut =
        shortcut_manager_
            ? shortcut_manager_->GetDisplayString("Window Browser")
            : gui::FormatCtrlShiftShortcut(ImGuiKey_B);
    if (ImGui::MenuItem(
            ICON_MD_APPS " Window Browser",
            browser_shortcut.empty() ? nullptr : browser_shortcut.c_str())) {
      window_manager_.TriggerShowWindowBrowser();
    }
    if (ImGui::MenuItem(ICON_MD_CALL_MERGE " Dock all popped windows", nullptr,
                        false, has_popped_in_category)) {
      window_manager_.DockCategoryToMain(session_id, category);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_VISIBILITY " Show all", nullptr, false,
                        bulk_actions_enabled)) {
      window_manager_.ShowAllWindowsInCategory(session_id, category);
    }
    const bool show_all_hovered =
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    if (ImGui::MenuItem(ICON_MD_VISIBILITY_OFF " Hide all", nullptr, false,
                        bulk_actions_enabled)) {
      window_manager_.HideAllWindowsInCategory(session_id, category);
    }
    const bool hide_all_hovered =
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    if (!bulk_actions_enabled && (show_all_hovered || hide_all_hovered) &&
        category == "Dungeon" && dungeon_workbench_mode) {
      ImGui::SetTooltip(
          tr("Switch to Window workflow to bulk-manage room windows."));
    }
    ImGui::EndPopup();
  }

  auto switch_to_dungeon_workbench_mode = [&]() -> bool {
    if (category != "Dungeon" || dungeon_workbench_mode) {
      return false;
    }
    if (set_dungeon_workflow_mode_) {
      set_dungeon_workflow_mode_(true);
      dungeon_workbench_mode = true;
      return true;
    }
    window_manager_.OpenWindow(session_id, "dungeon.workbench");
    // Workbench-local tool windows (Object/Door/Sprite/Item Selector, Palette,
    // Room Graphics/Tags, Custom Collision, Water Fill, Minecart) are NOT
    // auto-closed here. Users can keep a standalone copy open alongside the
    // Workbench drawer's embedded copy if they prefer that layout.
    for (const auto& descriptor :
         window_manager_.GetWindowsInCategory(session_id, "Dungeon")) {
      const std::string& window_id = descriptor.card_id;
      if (window_id == "dungeon.workbench") {
        continue;
      }
      if (window_manager_.IsWindowPinned(session_id, window_id)) {
        continue;
      }
      if (IsDungeonPanelModeWindow(window_id)) {
        window_manager_.CloseWindow(session_id, window_id);
      }
    }
    dungeon_workbench_mode = read_dungeon_workbench_mode();
    return dungeon_workbench_mode;
  };

  auto switch_to_dungeon_window_mode = [&]() -> bool {
    if (category != "Dungeon" || !dungeon_workbench_mode) {
      return false;
    }
    if (set_dungeon_workflow_mode_) {
      set_dungeon_workflow_mode_(false);
      dungeon_workbench_mode = false;
      return true;
    }
    window_manager_.CloseWindow(session_id, "dungeon.workbench");
    window_manager_.OpenWindow(session_id, "dungeon.room_selector");
    window_manager_.OpenWindow(session_id, "dungeon.room_matrix");
    dungeon_workbench_mode = read_dungeon_workbench_mode();
    return !dungeon_workbench_mode;
  };

  auto ensure_dungeon_window_mode_for_window =
      [&](const std::string& window_id) -> bool {
    if (category != "Dungeon" || !dungeon_workbench_mode ||
        !IsDungeonPanelModeWindow(window_id)) {
      return false;
    }
    return switch_to_dungeon_window_mode();
  };

  if (category == "Dungeon") {
    const float workflow_gap = compact_spacing;
    const float frame_pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
    const float min_needed_btn_w = std::max(
        ImGui::CalcTextSize(ICON_MD_WORKSPACES " Workbench").x + frame_pad_x,
        ImGui::CalcTextSize(ICON_MD_VIEW_QUILT " Windows").x + frame_pad_x);
    const float workflow_min_button_width =
        std::max(gui::ScaledPx(96.0f), min_needed_btn_w);
    const float workflow_available_width =
        std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const bool stack_workflow_buttons =
        workflow_available_width <
        (workflow_min_button_width * 2.0f + workflow_gap);
    const float workflow_button_width =
        stack_workflow_buttons
            ? workflow_available_width
            : std::max(workflow_min_button_width,
                       (workflow_available_width - workflow_gap) * 0.5f);
    const float workflow_button_height =
        std::max(24.0f, gui::LayoutHelpers::GetStandardWidgetHeight());
    auto draw_workflow_button =
        [&](const char* id, const char* icon, const char* label, bool active,
            const char* tooltip, const ImVec2& button_size) -> bool {
      const ImVec4 active_bg = gui::GetPrimaryVec4();
      const ImVec4 inactive_bg = gui::GetSurfaceContainerHighVec4();
      const ImVec4 inactive_hover = gui::GetSurfaceContainerHighestVec4();
      const ImVec4 text_col =
          active ? gui::TextColorForFill(active_bg, gui::GetOnPrimaryVec4())
                 : gui::GetOnSurfaceVec4();
      gui::StyleColorGuard colors(
          {{ImGuiCol_Button, active ? active_bg : inactive_bg},
           {ImGuiCol_ButtonHovered, active ? active_bg : inactive_hover},
           {ImGuiCol_ButtonActive, active ? active_bg : inactive_hover},
           {ImGuiCol_Text, text_col}});
      const std::string button_label =
          absl::StrFormat("%s %s##%s", icon, label, id);
      const bool clicked = ImGui::Button(button_label.c_str(), button_size);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (disable_windows) {
          ImGui::SetTooltip("Open a ROM to switch Dungeon workflow");
        } else if (tooltip && *tooltip) {
          ImGui::SetTooltip("%s", tooltip);
        }
      }
      return clicked;
    };
    const ImVec2 workflow_button_size(workflow_button_width,
                                      workflow_button_height);

    {
      gui::DisabledScope workflow_disabled(disable_windows);
      if (draw_workflow_button(
              "workflow_workbench", ICON_MD_WORKSPACES, "Workbench",
              dungeon_workbench_mode,
              "Workbench mode: integrated room browser + inspector",
              workflow_button_size)) {
        switch_to_dungeon_workbench_mode();
      }
      if (!stack_workflow_buttons) {
        ImGui::SameLine(0.0f, workflow_gap);
      }
      if (draw_workflow_button(
              "workflow_windows", ICON_MD_VIEW_QUILT, "Windows",
              !dungeon_workbench_mode,
              "Window mode: standalone Room List + Room Matrix + room windows",
              workflow_button_size)) {
        switch_to_dungeon_window_mode();
      }
    }
    ImGui::Separator();
  }

  ImGui::Spacing();

  if (disable_windows) {
    gui::TextWrapScope wrap_scope(0.0f);
    gui::ColoredText(ICON_MD_FOLDER_OPEN " Open a ROM to enable this category",
                     gui::ConvertColorToImVec4(theme.warning));
    ImGui::Spacing();
  }

  const auto pinned_windows = window_manager_.GetPinnedWindows();
  const ImVec4 disabled_text = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
  auto window_text_color = [&](bool visible) -> ImVec4 {
    if (disable_windows) {
      return disabled_text;
    }
    return visible ? gui::GetOnSurfaceVec4() : gui::GetTextSecondaryVec4();
  };
  const ImVec2 row_action_size = gui::ScaledSize(26.0f, 26.0f);
  auto draw_pin_toggle_button = [&](const std::string& widget_id,
                                    bool pinned) -> bool {
    gui::IdScope pin_id(widget_id.c_str());
    ImVec4 pin_col = pinned ? gui::ConvertColorToImVec4(theme.primary)
                            : gui::GetTextSecondaryVec4();
    if (!pinned) {
      pin_col.w *= 0.72f;
    }
    return gui::TransparentIconButton(ICON_MD_PUSH_PIN, row_action_size,
                                      pinned ? "Unpin window" : "Pin window",
                                      pinned, pin_col, "window_sidebar",
                                      widget_id.c_str());
  };
  auto draw_popout_toggle_button = [&](const std::string& widget_id,
                                       bool popped_out) -> bool {
    gui::IdScope popout_id(widget_id.c_str());
    ImVec4 popout_col = popped_out ? gui::ConvertColorToImVec4(theme.primary)
                                   : gui::GetTextSecondaryVec4();
    if (!popped_out) {
      popout_col.w *= 0.72f;
    }
    return gui::TransparentIconButton(
        popped_out ? ICON_MD_CALL_MERGE : ICON_MD_OPEN_IN_NEW, row_action_size,
        popped_out ? "Dock back into main window"
                   : "Pop out into separate window",
        popped_out, popout_col, "window_sidebar", widget_id.c_str());
  };

  auto ensure_dungeon_window_mode_for_window_and_toggle =
      [&](const WindowDescriptor& window) {
        const bool switched_mode =
            ensure_dungeon_window_mode_for_window(window.card_id);
        if (switched_mode) {
          window_manager_.OpenWindow(session_id, window.card_id);
        } else {
          window_manager_.ToggleWindow(session_id, window.card_id);
        }

        const bool new_visible =
            window.visibility_flag ? *window.visibility_flag : false;
        if (new_visible) {
          window_manager_.MarkWindowRecentlyUsed(window.card_id);
          window_manager_.TriggerWindowClicked(window.category);
          const std::string window_name =
              window_manager_.GetWorkspaceWindowName(window);
          if (!window_name.empty()) {
            ImGui::SetWindowFocus(window_name.c_str());
          }
        }
      };

  auto draw_window_row_controls = [&](const WindowDescriptor& window,
                                      bool in_pinned_section) {
    const bool is_pinned = window_manager_.IsWindowPinned(window.card_id);
    const bool can_popout = window.IsAdmitted();
    const bool popped_out = can_popout && window_manager_.IsWindowPoppedOut(
                                              session_id, window.card_id);
    const bool visible =
        window.visibility_flag ? *window.visibility_flag : false;
    const bool window_enabled =
        !disable_windows &&
        (!window.enabled_condition || window.enabled_condition());

    const std::string label = absl::StrFormat("%s  %s", window.icon.c_str(),
                                              window.display_name.c_str());
    const int action_count = can_popout ? 2 : 1;
    const float actions_w =
        row_action_size.x * action_count + compact_spacing * action_count;
    const float selectable_width =
        std::max(1.0f, ImGui::GetContentRegionAvail().x - actions_w);
    const char* scope_prefix =
        in_pinned_section ? "pinned_select_" : "window_select_";
    bool window_row_hovered = false;
    {
      gui::IdScope select_scope((scope_prefix + window.card_id).c_str());
      const bool needs_local_disable = !disable_windows && !window_enabled;
      gui::DisabledScope local_disabled(needs_local_disable);
      const ImVec4 row_text_color =
          window_enabled ? window_text_color(visible) : disabled_text;
      ImVec4 active_header = gui::GetPrimaryVec4();
      active_header.w = 0.16f;
      ImVec4 hovered_header = gui::GetPrimaryVec4();
      hovered_header.w = 0.24f;
      gui::StyleColorGuard row_colors({
          {ImGuiCol_Text, row_text_color},
          {ImGuiCol_Header, active_header},
          {ImGuiCol_HeaderHovered, hovered_header},
          {ImGuiCol_HeaderActive, hovered_header},
      });
      const ImVec2 row_pos = ImGui::GetCursorScreenPos();
      ImVec2 item_size(selectable_width, row_action_size.y);
      if (ImGui::Selectable(label.c_str(), visible && window_enabled,
                            ImGuiSelectableFlags_None, item_size)) {
        if (window_enabled) {
          ensure_dungeon_window_mode_for_window_and_toggle(window);
        }
      }
      if (visible && window_enabled) {
        const float accent_w = gui::ScaledPx(3.0f);
        ImGui::GetWindowDrawList()->AddRectFilled(
            row_pos, ImVec2(row_pos.x + accent_w, row_pos.y + item_size.y),
            ImGui::GetColorU32(gui::GetPrimaryVec4()));
      }
      window_row_hovered =
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
      const bool truncated =
          ImGui::CalcTextSize(label.c_str()).x > selectable_width;
      const std::string formatted_shortcut =
          FormatShortcutHint(window.shortcut_hint);
      if (window_row_hovered && (truncated || !formatted_shortcut.empty() ||
                                 !window_enabled || popped_out)) {
        ImGui::BeginTooltip();
        if (!formatted_shortcut.empty()) {
          ImGui::Text("%s (%s)", window.display_name.c_str(),
                      formatted_shortcut.c_str());
        } else {
          ImGui::TextUnformatted(window.display_name.c_str());
        }
        if (!window_enabled) {
          const char* reason =
              !window.disabled_tooltip.empty()
                  ? window.disabled_tooltip.c_str()
                  : (disable_windows ? "Open a ROM to enable this window"
                                     : "Currently unavailable");
          gui::ColoredText(reason, gui::ConvertColorToImVec4(theme.warning));
        } else if (popped_out) {
          gui::ColoredText("Popped out in separate window",
                           gui::GetPrimaryVec4());
        }
        ImGui::EndTooltip();
      }
      const std::string ctx_id =
          absl::StrFormat("##WindowRowCtx_%s%s",
                          in_pinned_section ? "pin_" : "", window.card_id);
      if (ImGui::BeginPopupContextItem(ctx_id.c_str())) {
        if (ImGui::MenuItem(ICON_MD_CENTER_FOCUS_STRONG " Focus Window",
                            nullptr, false, visible)) {
          const std::string window_name =
              window_manager_.GetWorkspaceWindowName(window);
          if (!window_name.empty()) {
            ImGui::SetWindowFocus(window_name.c_str());
          } else if (!window.window_title.empty()) {
            ImGui::SetWindowFocus(window.window_title.c_str());
          }
          window_manager_.TriggerWindowClicked(window.category);
        }
        if (ImGui::MenuItem(visible ? ICON_MD_VISIBILITY_OFF " Hide"
                                    : ICON_MD_VISIBILITY " Show",
                            formatted_shortcut.empty()
                                ? nullptr
                                : formatted_shortcut.c_str(),
                            false, window_enabled)) {
          ensure_dungeon_window_mode_for_window_and_toggle(window);
        }
        if (ImGui::MenuItem(is_pinned ? ICON_MD_PUSH_PIN " Unpin window"
                                      : ICON_MD_PUSH_PIN " Pin window")) {
          window_manager_.SetWindowPinned(session_id, window.card_id,
                                          !is_pinned);
        }
        if (can_popout &&
            ImGui::MenuItem(popped_out ? ICON_MD_CALL_MERGE
                                " Dock back into main window"
                                       : ICON_MD_OPEN_IN_NEW
                                " Pop out into separate window",
                            nullptr, false, window_enabled || popped_out)) {
          if (popped_out) {
            window_manager_.DockWindowToMain(session_id, window.card_id);
          } else {
            window_manager_.PopOutWindow(session_id, window.card_id);
          }
        }

        ImGui::Separator();
        const std::string close_others_label =
            absl::StrFormat("%s Close Other Windows in %s", ICON_MD_FILTER_NONE,
                            category.c_str());
        if (ImGui::MenuItem(close_others_label.c_str(), nullptr, false,
                            bulk_actions_enabled && has_category_windows)) {
          // Hide every other window in this category; keep `window` visible.
          window_manager_.ShowOnlyWindow(session_id, window.card_id);
        }
        const std::string show_all_label = absl::StrFormat(
            "%s Show All Windows in %s", ICON_MD_VISIBILITY, category.c_str());
        if (ImGui::MenuItem(show_all_label.c_str(), nullptr, false,
                            bulk_actions_enabled && has_category_windows)) {
          window_manager_.ShowAllWindowsInCategory(session_id, category);
        }
        const std::string hide_all_label =
            absl::StrFormat("%s Hide All Windows in %s", ICON_MD_VISIBILITY_OFF,
                            category.c_str());
        if (ImGui::MenuItem(hide_all_label.c_str(), nullptr, false,
                            bulk_actions_enabled && has_category_windows)) {
          window_manager_.HideAllWindowsInCategory(session_id, category);
        }
        ImGui::EndPopup();
      }
    }
    if (can_popout) {
      ImGui::SameLine(0.0f, compact_spacing);
      const std::string popout_widget_id = absl::StrFormat(
          "popout_%s%s", in_pinned_section ? "pin_" : "", window.card_id);
      if (draw_popout_toggle_button(popout_widget_id, popped_out)) {
        if (popped_out) {
          window_manager_.DockWindowToMain(session_id, window.card_id);
        } else {
          window_manager_.PopOutWindow(session_id, window.card_id);
        }
      }
    }
    ImGui::SameLine(0.0f, compact_spacing);
    const std::string pin_widget_id = absl::StrFormat(
        "pin_%s%s", in_pinned_section ? "pinned_" : "", window.card_id);
    if (draw_pin_toggle_button(pin_widget_id, is_pinned)) {
      window_manager_.SetWindowPinned(session_id, window.card_id, !is_pinned);
    }
  };

  bool pinned_section_open = false;
  if (sidebar_search_[0] == '\0' && !pinned_windows.empty()) {
    gui::DisabledScope pinned_disabled(disable_windows);
    bool has_pinned_in_category = false;
    for (const auto& window_id : pinned_windows) {
      const auto* window =
          window_manager_.GetWindowDescriptor(session_id, window_id);
      if (window && window->category == category && window->IsAdmitted()) {
        has_pinned_in_category = true;
        break;
      }
    }

    if (has_pinned_in_category) {
      pinned_section_open = ImGui::CollapsingHeader(
          ICON_MD_PUSH_PIN " Pinned Windows", ImGuiTreeNodeFlags_DefaultOpen);
      if (pinned_section_open) {
        for (const auto& window_id : pinned_windows) {
          const auto* window =
              window_manager_.GetWindowDescriptor(session_id, window_id);
          if (!window || window->category != category ||
              !window->IsAdmitted()) {
            continue;
          }
          draw_window_row_controls(*window, /*in_pinned_section=*/true);
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
      }
    }
  }

  auto windows = window_manager_.GetWindowsSortedByMRU(session_id, category);
  const bool filtering = sidebar_search_[0] != '\0';

  // Bucket windows into sidebar sections (Core / Editors / Rooms / Advanced /
  // other). Pinned rows that already appear in the Pinned header are skipped.
  std::map<std::string, std::vector<WindowDescriptor>> sections;
  for (const auto& window : windows) {
    if (!window.IsListedInWindowBrowser()) {
      continue;
    }
    if (ShouldOmitWindowInSidebar(window.card_id, dungeon_workbench_mode)) {
      continue;
    }
    if (!MatchesWindowSearch(sidebar_search_, window.display_name,
                             window.card_id, window.shortcut_hint)) {
      continue;
    }
    const bool is_pinned = window_manager_.IsWindowPinned(window.card_id);
    if (pinned_section_open && is_pinned) {
      continue;
    }
    sections[SidebarSectionFor(window)].push_back(window);
  }

  // Within each section: priority ascending, then display name.
  for (auto& [section_name, section_windows] : sections) {
    (void)section_name;
    std::sort(section_windows.begin(), section_windows.end(),
              [](const WindowDescriptor& a, const WindowDescriptor& b) {
                if (a.priority != b.priority) {
                  return a.priority < b.priority;
                }
                return a.display_name < b.display_name;
              });
  }

  constexpr const char* kPreferredSectionOrder[] = {
      "Core",
      "Editors",
      "Rooms",
      "Advanced",
  };
  std::vector<std::string> section_order;
  for (const char* preferred : kPreferredSectionOrder) {
    if (sections.count(preferred)) {
      section_order.emplace_back(preferred);
    }
  }
  for (const auto& [name, _] : sections) {
    if (std::find(section_order.begin(), section_order.end(), name) ==
        section_order.end()) {
      section_order.push_back(name);
    }
  }

  auto draw_window_row = [&](const WindowDescriptor& window) {
    draw_window_row_controls(window, /*in_pinned_section=*/false);
  };

  const EditorContextSnapshot context_snapshot =
      context_provider_ ? context_provider_(category) : EditorContextSnapshot{};
  const bool has_context = HasRenderableContext(context_snapshot);
  const bool window_content_open = ImGui::BeginChild(
      "##WindowContent", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
  if (window_content_open) {
    int rendered_window_count = 0;
    {
      gui::DisabledScope windows_disabled(disable_windows);
      for (const std::string& section_name : section_order) {
        auto it = sections.find(section_name);
        if (it == sections.end() || it->second.empty()) {
          continue;
        }

        // Search results are flat so a previously collapsed section cannot hide
        // a match. Do not change the ordinary section's saved expansion state.
        if (filtering) {
          for (const auto& window : it->second) {
            draw_window_row(window);
            ++rendered_window_count;
          }
          continue;
        }

        // Flat sections: the sidebar already provides search and one scroll
        // surface. A saved closed header must not hide an editing tool.
        ImGui::SeparatorText(section_name.c_str());
        for (const auto& window : it->second) {
          draw_window_row(window);
          ++rendered_window_count;
        }
      }
    }

    if (rendered_window_count == 0) {
      if (filtering) {
        gui::EmptyStateOptions empty_opts;
        empty_opts.icon = ICON_MD_SEARCH_OFF;
        empty_opts.title = "No matching windows";
        empty_opts.detail =
            "No windows in this category match the current filter.";
        empty_opts.action_label = "Clear filter";
        empty_opts.compact = true;
        if (gui::DrawEmptyState(empty_opts)) {
          sidebar_search_[0] = '\0';
        }
      } else if (!pinned_section_open && !has_context && !disable_windows) {
        gui::EmptyStateOptions empty_opts;
        empty_opts.icon = ICON_MD_INBOX;
        empty_opts.title = "No windows available";
        if (category == "Dungeon" && dungeon_workbench_mode) {
          empty_opts.detail =
              "Room selector and entrance windows are hidden in Workbench "
              "mode.";
          empty_opts.action_label = "Switch to Windows";
          empty_opts.on_action = [&]() {
            switch_to_dungeon_window_mode();
          };
        } else {
          empty_opts.detail =
              "No dockable windows are registered for this category.";
        }
        empty_opts.compact = true;
        gui::DrawEmptyState(empty_opts);
      }
    }
  }
  if (window_content_open && has_context)
    DrawEditorContext(session_id, category, context_snapshot);

  auto draw_sidebar_background_context_menu = [&]() {
    if (!ImGui::BeginPopupContextWindow("##WindowSidebarBgCtx",
                                        ImGuiPopupFlags_MouseButtonRight |
                                            ImGuiPopupFlags_NoOpenOverItems)) {
      return;
    }
    const bool category_bulk_ok = bulk_actions_enabled && has_category_windows;
    const std::string show_all_label = absl::StrFormat(
        "%s Show All Windows in %s", ICON_MD_VISIBILITY, category.c_str());
    if (ImGui::MenuItem(show_all_label.c_str(), nullptr, false,
                        category_bulk_ok)) {
      window_manager_.ShowAllWindowsInCategory(session_id, category);
    }
    const std::string hide_all_label = absl::StrFormat(
        "%s Hide All Windows in %s", ICON_MD_VISIBILITY_OFF, category.c_str());
    if (ImGui::MenuItem(hide_all_label.c_str(), nullptr, false,
                        category_bulk_ok)) {
      window_manager_.HideAllWindowsInCategory(session_id, category);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_CHEVRON_LEFT " Collapse Sidebar")) {
      window_manager_.SetSidebarExpanded(false);
    }
    ImGui::EndPopup();
  };

  // Empty-space right-click inside the window list.
  if (window_content_open) {
    draw_sidebar_background_context_menu();
  }
  ImGui::EndChild();

  // Same empty-space menu on SidePanel chrome/padding.
  draw_sidebar_background_context_menu();

  const float handle_width = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
  const ImVec2 panel_pos = ImGui::GetWindowPos();
  const float panel_draw_height = ImGui::GetWindowHeight();
  float splitter_width_val = panel_width;
  const float min_splitter_w = min_panel_width;
  const float max_splitter_w = std::max(
      min_splitter_w, std::min(side_bounds.max_width, max_panel_width));
  gui::VerticalPanelSplitterOptions splitter_opts;
  splitter_opts.width = handle_width;
  splitter_opts.invert_delta = false;
  splitter_opts.reset_value =
      WorkspaceWindowManager::GetSidePanelWidthForViewport(work_size.x);
  splitter_opts.draw_line_at_edge = true;
  splitter_opts.edge_line_x_offset = handle_width - 1.0f;
  splitter_opts.restore_cursor = false;
  const gui::PanelSplitterResult split_res = gui::DrawVerticalPanelSplitterAt(
      "##SidePanelResizeHandle",
      ImVec2(panel_pos.x + panel_width - handle_width, panel_pos.y),
      panel_draw_height, &splitter_width_val, min_splitter_w, max_splitter_w,
      splitter_opts);
  if (split_res.reset_requested) {
    window_manager_.ResetSidePanelWidth();
  } else if (split_res.dragging) {
    window_manager_.SetActiveSidePanelWidth(splitter_width_val, work_size.x);
  }
}

}  // namespace editor
}  // namespace yaze
