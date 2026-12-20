#include "app/editor/menu/status_bar.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "absl/strings/str_format.h"
#include "app/editor/events/core_events.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "util/build_identity.h"

namespace yaze {
namespace editor {

struct StatusBar::ThisBuildState {
  util::BuildIdentityOptions options;
  util::BuildIdentity identity;
  util::BuildChangelog changelog;
  bool identity_loaded = false;
  bool changelog_loaded = false;
};

StatusBar::StatusBar() = default;
StatusBar::~StatusBar() = default;

namespace {

ImVec4 WorkflowStatusColor(ProjectWorkflowState state) {
  switch (state) {
    case ProjectWorkflowState::kRunning:
      return gui::GetInfoColor();
    case ProjectWorkflowState::kSuccess:
      return gui::GetSuccessColor();
    case ProjectWorkflowState::kFailure:
      return gui::GetErrorColor();
    case ProjectWorkflowState::kIdle:
    default:
      return gui::GetTextSecondaryVec4();
  }
}

const char* WorkflowStatusIcon(const ProjectWorkflowStatus& status,
                               const char* fallback) {
  switch (status.state) {
    case ProjectWorkflowState::kRunning:
      return ICON_MD_SYNC;
    case ProjectWorkflowState::kSuccess:
      return ICON_MD_CHECK_CIRCLE;
    case ProjectWorkflowState::kFailure:
      return ICON_MD_ERROR;
    case ProjectWorkflowState::kIdle:
    default:
      return fallback;
  }
}

float WorkflowStatusWidth(const ProjectWorkflowStatus& status,
                          const char* fallback_icon) {
  if (!status.visible) {
    return 0.0f;
  }
  const std::string label =
      absl::StrFormat("%s %s", WorkflowStatusIcon(status, fallback_icon),
                      status.summary.empty() ? status.label : status.summary);
  return ImGui::CalcTextSize(label.c_str()).x + gui::ScaledPx(24.0f);
}

// Applies interactive affordances (hand cursor, click callback, tooltip) to the
// most recently drawn segment item. Call immediately after the segment text
// has been rendered so `ImGui::IsItemHovered()` / `IsItemClicked()` refer to it.
void ApplySegmentInteraction(const StatusBarSegmentOptions& opts) {
  const bool interactive = static_cast<bool>(opts.on_click);
  if (interactive && ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  if (!opts.tooltip.empty() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", opts.tooltip.c_str());
  }
  if (interactive && ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    opts.on_click();
  }
}

bool IsTabularStatusValue(const std::string& value) {
  for (unsigned char ch : value) {
    if (std::isdigit(ch) != 0) {
      return true;
    }
  }
  return false;
}

float MeasureZoomSegmentWidth(const std::string& label) {
  const float icon_w = ImGui::CalcTextSize(ICON_MD_ZOOM_IN).x;
  const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
  float pct_w = 0.0f;
  {
    gui::ScopedTabularFont tabular;
    pct_w = ImGui::CalcTextSize(label.c_str()).x;
  }
  return icon_w + gap + pct_w;
}

}  // namespace

float StatusBar::GetScaledHeight() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return kStatusBarHeight;
  }
  const ImGuiStyle& style = ImGui::GetStyle();
  const bool touch_mode = gui::LayoutHelpers::IsTouchDevice();
  const float base_height =
      touch_mode ? std::max(kStatusBarHeight, kStatusBarTouchHeight)
                 : kStatusBarHeight;
  const float scaled_height = gui::ScaledPx(base_height);
  const float panel_padding_y = gui::ScaledPx(touch_mode ? 7.0f : 4.0f);
  const float live_font_size =
      std::round((style.FontSizeBase > 0.0f ? style.FontSizeBase : 13.0f) *
                 gui::GetEffectiveUiScale());
  const float frame_h = live_font_size + style.FramePadding.y * 2.0f;
  const float min_content_height = std::max(
      live_font_size + panel_padding_y * 2.0f, frame_h + gui::ScaledPx(2.0f));
  return std::ceil(std::max(scaled_height, min_content_height));
}

float StatusBar::GetHeight() const {
  if (!enabled_) {
    return 0.0f;
  }
  return GetScaledHeight();
}

void StatusBar::Initialize(GlobalEditorContext* context) {
  context_ = context;
  if (context_) {
    // Subscribe to UI status updates
    context_->GetEventBus().Subscribe<StatusUpdateEvent>(
        [this](const StatusUpdateEvent& e) { HandleStatusUpdate(e); });

    // Subscribe to selection changes from any editor
    context_->GetEventBus().Subscribe<SelectionChangedEvent>(
        [this](const SelectionChangedEvent& e) {
          if (e.IsEmpty()) {
            ClearSelection();
          } else {
            SetSelection(static_cast<int>(e.Count()));
          }
        });

    // Subscribe to zoom changes from any canvas
    context_->GetEventBus().Subscribe<ZoomChangedEvent>(
        [this](const ZoomChangedEvent& e) { SetZoom(e.new_zoom); });
  }
}

void StatusBar::HandleStatusUpdate(const StatusUpdateEvent& event) {
  switch (event.type) {
    case StatusUpdateEvent::Type::Cursor:
      SetCursorPosition(event.x, event.y,
                        event.text.empty() ? nullptr : event.text.c_str());
      break;
    case StatusUpdateEvent::Type::Selection:
      SetSelection(event.count, event.width, event.height);
      break;
    case StatusUpdateEvent::Type::Zoom:
      SetZoom(event.zoom);
      break;
    case StatusUpdateEvent::Type::Mode:
      SetEditorMode(event.text);
      break;
    case StatusUpdateEvent::Type::Clear:
      // Compatibility path: older callers may still emit Clear, but we no
      // longer allow that event to wipe cursor/selection/zoom segments that can
      // be owned by legacy event producers outside the new ContributeStatus()
      // path.
      ClearEditorContributions();
      break;
    default:
      break;
  }
}

void StatusBar::SetSessionInfo(size_t session_id, size_t total_sessions,
                               const std::string& display_name) {
  session_id_ = session_id;
  total_sessions_ = total_sessions;
  session_display_name_ = display_name;
}

void StatusBar::SetActiveEditor(const std::string& name) {
  SetActiveEditor(name, StatusBarSegmentOptions{});
}

void StatusBar::SetActiveEditor(const std::string& name,
                                StatusBarSegmentOptions options) {
  has_active_editor_ = !name.empty();
  active_editor_ = name;
  active_editor_options_ = std::move(options);
}

void StatusBar::ClearActiveEditor() {
  has_active_editor_ = false;
  active_editor_.clear();
  active_editor_options_ = {};
}

void StatusBar::SetDirtyScope(const std::string& short_label) {
  SetDirtyScope(short_label, StatusBarSegmentOptions{});
}

void StatusBar::SetDirtyScope(const std::string& short_label,
                              StatusBarSegmentOptions options) {
  has_dirty_scope_ = !short_label.empty();
  dirty_scope_ = short_label;
  dirty_scope_options_ = std::move(options);
}

void StatusBar::ClearDirtyScope() {
  has_dirty_scope_ = false;
  dirty_scope_.clear();
  dirty_scope_options_ = {};
}

void StatusBar::SetNotification(const std::string& message) {
  SetNotification(message, StatusBarSegmentOptions{});
}

void StatusBar::SetNotification(const std::string& message,
                                StatusBarSegmentOptions options) {
  has_notification_ = !message.empty();
  notification_ = message;
  notification_options_ = std::move(options);
}

void StatusBar::ClearNotification() {
  has_notification_ = false;
  notification_.clear();
  notification_options_ = {};
}

void StatusBar::SetCursorPosition(int x, int y, const char* label) {
  has_cursor_ = true;
  cursor_x_ = x;
  cursor_y_ = y;
  cursor_label_ = label ? label : "Pos";
  cursor_options_ = {};
}

void StatusBar::SetCursorPosition(int x, int y, const char* label,
                                  StatusBarSegmentOptions options) {
  has_cursor_ = true;
  cursor_x_ = x;
  cursor_y_ = y;
  cursor_label_ = label ? label : "Pos";
  cursor_options_ = std::move(options);
}

void StatusBar::ClearCursorPosition() {
  has_cursor_ = false;
  cursor_options_ = {};
}

void StatusBar::SetSelection(int count, int width, int height) {
  has_selection_ = true;
  selection_count_ = count;
  selection_width_ = width;
  selection_height_ = height;
}

void StatusBar::ClearSelection() {
  has_selection_ = false;
}

void StatusBar::SetZoom(float level) {
  has_zoom_ = true;
  zoom_level_ = level;
  zoom_options_ = {};
}

void StatusBar::SetZoom(float level, StatusBarSegmentOptions options) {
  has_zoom_ = true;
  zoom_level_ = level;
  zoom_options_ = std::move(options);
}

void StatusBar::ClearZoom() {
  has_zoom_ = false;
  zoom_options_ = {};
}

void StatusBar::SetEditorMode(const std::string& mode) {
  has_mode_ = true;
  editor_mode_ = mode;
  mode_options_ = {};
}

void StatusBar::SetEditorMode(const std::string& mode,
                              StatusBarSegmentOptions options) {
  has_mode_ = true;
  editor_mode_ = mode;
  mode_options_ = std::move(options);
}

void StatusBar::ClearEditorMode() {
  has_mode_ = false;
  editor_mode_.clear();
  mode_options_ = {};
}

void StatusBar::SetCustomSegment(const std::string& key,
                                 const std::string& value) {
  SetCustomSegment(key, value, StatusBarSegmentOptions{});
}

void StatusBar::SetCustomSegment(const std::string& key,
                                 const std::string& value,
                                 StatusBarSegmentOptions options) {
  for (auto& seg : custom_segments_) {
    if (seg.key == key) {
      seg.value = value;
      seg.options = std::move(options);
      return;
    }
  }
  custom_segments_.push_back({key, value, std::move(options)});
}

void StatusBar::ClearCustomSegment(const std::string& key) {
  custom_segments_.erase(
      std::remove_if(custom_segments_.begin(), custom_segments_.end(),
                     [&](const CustomSegment& s) { return s.key == key; }),
      custom_segments_.end());
}

void StatusBar::ClearAllContext() {
  ClearCursorPosition();
  ClearSelection();
  ClearZoom();
  ClearEditorMode();
  ClearActiveEditor();
  ClearDirtyScope();
  custom_segments_.clear();
}

void StatusBar::ClearEditorContributions() {
  ClearEditorMode();
  custom_segments_.clear();
}

void StatusBar::SetAgentInfo(const std::string& provider,
                             const std::string& model, bool active) {
  has_agent_ = true;
  agent_provider_ = provider;
  agent_model_ = model;
  agent_active_ = active;
}

void StatusBar::ClearAgentInfo() {
  has_agent_ = false;
  agent_provider_.clear();
  agent_model_.clear();
  agent_active_ = false;
}

void StatusBar::SetRootWorkspaceSwitcher(RootWorkspaceSwitcherConfig config) {
  root_switcher_ = std::move(config);
}

void StatusBar::SetUiAnnotateCallback(std::function<void()> callback) {
  ui_annotate_callback_ = std::move(callback);
}

void StatusBar::SetUiAnnotateState(bool active, int saved_count) {
  ui_annotate_active_ = active;
  ui_annotate_saved_count_ = std::max(0, saved_count);
}

bool StatusBar::IsCategoryRomRequired(const std::string& category) {
  return category != "Emulator" && category != "Agent" &&
         category != "Planning";
}

std::string StatusBar::BuildRootSwitcherButtonLabel(
    const RootWorkspaceSwitcherConfig& config) {
  std::string active = !config.active_editor_label.empty()
                           ? config.active_editor_label
                           : config.active_category;
  if (active == WorkspaceWindowManager::kDashboardCategory) {
    active.clear();
  }
  if (!active.empty()) {
    return absl::StrFormat("%s Workspace / %s %s", ICON_MD_WORKSPACES,
                           active.c_str(), ICON_MD_ARROW_DROP_DOWN);
  }
  return absl::StrFormat("%s Workspace %s", ICON_MD_WORKSPACES,
                         ICON_MD_ARROW_DROP_DOWN);
}

void StatusBar::PrepareRootWorkspaceSwitcherPopupPosition(float anchor_min_x,
                                                          float anchor_min_y,
                                                          float anchor_max_x,
                                                          float anchor_max_y) {
  (void)anchor_max_x;
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const float em = (ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f)
                       ? ImGui::GetFontSize()
                       : 13.0f;
  const float min_w = std::max(gui::ScaledPx(260.0f), em * 20.0f);
  const float max_w = std::max(gui::ScaledPx(380.0f), em * 28.0f);
  const float margin = std::max(gui::ScaledPx(6.0f), em * 0.4f);
  const float gap = std::max(gui::ScaledPx(4.0f), em * 0.25f);

  float clamped_min_w = min_w;
  float clamped_max_w = max_w;
  float max_h = em * 36.0f;

  if (viewport != nullptr) {
    const float work_w = std::max(120.0f, viewport->WorkSize.x - margin * 2.0f);
    const float work_h = std::max(120.0f, viewport->WorkSize.y * 0.82f);
    clamped_max_w = std::min(clamped_max_w, work_w);
    clamped_min_w = std::min(clamped_min_w, clamped_max_w);
    max_h = work_h;

    const float popup_x =
        std::clamp(anchor_min_x, viewport->WorkPos.x + margin,
                   std::max(viewport->WorkPos.x + margin,
                            viewport->WorkPos.x + viewport->WorkSize.x -
                                clamped_min_w - margin));
    const float mid_y = viewport->WorkPos.y + viewport->WorkSize.y * 0.5f;
    if (anchor_max_y > mid_y) {
      const float popup_y =
          std::max(viewport->WorkPos.y + margin, anchor_min_y - gap);
      ImGui::SetNextWindowPos(ImVec2(popup_x, popup_y), ImGuiCond_Appearing,
                              ImVec2(0.0f, 1.0f));
    } else {
      const float popup_y =
          std::min(viewport->WorkPos.y + viewport->WorkSize.y - margin,
                   anchor_max_y + gap);
      ImGui::SetNextWindowPos(ImVec2(popup_x, popup_y), ImGuiCond_Appearing,
                              ImVec2(0.0f, 0.0f));
    }
    ImGui::SetNextWindowViewport(viewport->ID);
  }
  ImGui::SetNextWindowSizeConstraints(ImVec2(clamped_min_w, 0.0f),
                                      ImVec2(clamped_max_w, max_h));
}

void StatusBar::DrawRootWorkspaceSwitcherPopup(
    const RootWorkspaceSwitcherConfig& config) {
  const float em = (ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f)
                       ? ImGui::GetFontSize()
                       : 13.0f;
  gui::StyleVarGuard popup_style({
      {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.75f, em * 0.6f)},
      {ImGuiStyleVar_ItemSpacing, ImVec2(em * 0.5f, em * 0.35f)},
      {ImGuiStyleVar_FrameRounding, std::max(gui::ScaledPx(4.0f), em * 0.25f)},
  });

  if (!ImGui::BeginPopup(kRootWorkspaceSwitcherPopupId)) {
    return;
  }

  gui::ColoredText(ICON_MD_WORKSPACES " Root Workspace", gui::GetPrimaryVec4());
  if (!config.active_category.empty() &&
      config.active_category != WorkspaceWindowManager::kDashboardCategory) {
    ImGui::SameLine();
    ImGui::TextDisabled("(%s)", config.active_category.c_str());
  }
  ImGui::Separator();

  // 1. Switch Editor
  ImGui::TextDisabled("%s", tr("Switch Editor"));
  const std::vector<std::string> fallback_categories =
      EditorRegistry::GetAllEditorCategories();
  const auto& raw_categories =
      config.categories.empty() ? fallback_categories : config.categories;
  std::vector<std::string> categories;
  categories.reserve(raw_categories.size());
  for (const auto& cat : raw_categories) {
    if (cat.empty() || cat == WorkspaceWindowManager::kDashboardCategory) {
      continue;
    }
    categories.push_back(cat);
  }

  const int columns = ImGui::GetContentRegionAvail().x >= em * 18.0f ? 2 : 1;
  if (!categories.empty() &&
      ImGui::BeginTable("##RootSwitcherEditorsTable", columns,
                        ImGuiTableFlags_SizingStretchSame)) {
    for (const auto& cat : categories) {
      ImGui::TableNextColumn();
      const bool enabled = config.has_rom || !IsCategoryRomRequired(cat);
      const bool is_active = (cat == config.active_category);
      const std::string icon = WorkspaceWindowManager::GetCategoryIcon(cat);
      const std::string label = absl::StrFormat(
          "%s %s###RootSwitcherCat_%s", icon.c_str(), cat.c_str(), cat.c_str());

      {
        gui::DisabledScope disabled(!enabled);
        std::optional<gui::StyleColorGuard> active_color;
        if (is_active && enabled) {
          active_color.emplace(ImGuiCol_Text, gui::GetPrimaryVec4());
        }
        if (ImGui::Selectable(label.c_str(), is_active)) {
          if (enabled && config.on_select_category) {
            config.on_select_category(cat);
          }
          ImGui::CloseCurrentPopup();
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("RootWorkspaceSwitcherPopup/Editor:%s",
                            cat.c_str()),
            "menuitem", ImGui::GetItemID(), "",
            {.label = cat,
             .window_name = kRootWorkspaceSwitcherPopupId,
             .enabled = enabled});
      }
      if (!enabled &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tr("Open a ROM to use this editor"));
      }
    }
    ImGui::EndTable();
  }

  // 2. Dungeon Workflow (when ROM loaded / Dungeon available)
  if (config.dungeon_available) {
    ImGui::Separator();
    const bool dungeon_expanded = (config.active_category == "Dungeon");

    auto draw_dungeon_workflow_body = [&]() {
      const float mode_gap = em * 0.4f;
      const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
      const bool stack_modes = avail_w < em * 18.0f;
      const float mode_btn_w =
          stack_modes ? avail_w
                      : std::max(em * 8.0f, (avail_w - mode_gap) * 0.5f);

      auto draw_mode_btn = [&](const char* label, const char* id, bool active,
                               bool target_mode) {
        const ImVec4 active_bg = gui::GetPrimaryVec4();
        const ImVec4 inactive_bg = gui::GetSurfaceContainerHighVec4();
        const ImVec4 inactive_hover = gui::GetSurfaceContainerHighestVec4();
        const ImVec4 text_col =
            active ? gui::TextColorForFill(active_bg, gui::GetOnPrimaryVec4())
                   : gui::GetOnSurfaceVec4();
        gui::StyleColorGuard colors({
            {ImGuiCol_Button, active ? active_bg : inactive_bg},
            {ImGuiCol_ButtonHovered, active ? active_bg : inactive_hover},
            {ImGuiCol_ButtonActive, active ? active_bg : inactive_hover},
            {ImGuiCol_Text, text_col},
        });
        const std::string full_label = absl::StrFormat("%s###%s", label, id);
        if (ImGui::Button(full_label.c_str(), ImVec2(mode_btn_w, 0.0f))) {
          if (config.on_set_dungeon_workflow_mode) {
            config.on_set_dungeon_workflow_mode(target_mode);
          }
          ImGui::CloseCurrentPopup();
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("RootWorkspaceSwitcherPopup/Button:%s", id),
            "button", ImGui::GetItemID(), "",
            {.label = label, .window_name = kRootWorkspaceSwitcherPopupId});
      };

      draw_mode_btn(ICON_MD_WORKSPACES " Dungeon Workbench",
                    "RootSwitcherDungeonWorkbench",
                    config.dungeon_workbench_mode, true);
      if (!stack_modes) {
        ImGui::SameLine(0.0f, mode_gap);
      }
      draw_mode_btn(ICON_MD_VIEW_QUILT " Modular Windows",
                    "RootSwitcherDungeonModular",
                    !config.dungeon_workbench_mode, false);

      struct DungeonToolToggle {
        const char* window_id;
        const char* label;
        const char* icon;
      };
      static constexpr DungeonToolToggle kDungeonTools[] = {
          {"dungeon.object_selector", "Object Selector", ICON_MD_SELECT_ALL},
          {"dungeon.room_matrix", "Room Matrix", ICON_MD_VIEW_QUILT},
          {"dungeon.room_graphics", "Room Graphics", ICON_MD_LAYERS},
          {"dungeon.palette_editor", "Palette Editor", ICON_MD_PALETTE},
      };
      for (const auto& tool : kDungeonTools) {
        const bool open = config.is_window_open
                              ? config.is_window_open(tool.window_id)
                              : false;
        const std::string item_label =
            absl::StrFormat("%s %s###RootSwitcherToggle_%s", tool.icon,
                            tool.label, tool.window_id);
        if (ImGui::MenuItem(item_label.c_str(), nullptr, open)) {
          if (config.on_toggle_window) {
            config.on_toggle_window(tool.window_id);
          }
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("RootWorkspaceSwitcherPopup/Toggle:%s",
                            tool.window_id),
            "menuitem", ImGui::GetItemID(), "",
            {.label = tool.label,
             .window_name = kRootWorkspaceSwitcherPopupId});
      }
    };

    if (dungeon_expanded) {
      ImGui::TextDisabled("%s", tr("Dungeon Workflow"));
      draw_dungeon_workflow_body();
    } else if (ImGui::BeginMenu(ICON_MD_CASTLE " Dungeon Workflow")) {
      draw_dungeon_workflow_body();
      ImGui::EndMenu();
    }
  }

  // 3. Quick Actions / Workflow
  ImGui::Separator();
  ImGui::TextDisabled("%s", tr("Quick Actions"));

  auto draw_quick_action = [&](const char* label, const char* id,
                               const char* icon, bool enabled,
                               const std::function<void()>& on_click,
                               const char* disabled_tooltip = nullptr) {
    const std::string item_label =
        absl::StrFormat("%s %s###RootSwitcherAction_%s", icon, label, id);
    if (ImGui::MenuItem(item_label.c_str(), nullptr, false, enabled)) {
      if (on_click) {
        on_click();
      }
      ImGui::CloseCurrentPopup();
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        absl::StrFormat("RootWorkspaceSwitcherPopup/Action:%s", id), "menuitem",
        ImGui::GetItemID(), "",
        {.label = label,
         .window_name = kRootWorkspaceSwitcherPopupId,
         .enabled = enabled});
    if (!enabled && disabled_tooltip &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", disabled_tooltip);
    }
  };

  draw_quick_action("Build", "Build", ICON_MD_BUILD, config.has_project,
                    config.on_build_project, tr("Open a project to build"));
  draw_quick_action("Run", "Run", ICON_MD_PLAY_ARROW, config.has_project,
                    config.on_run_project, tr("Open a project to run"));
  draw_quick_action("Sessions", "Sessions", ICON_MD_SWITCH_ACCOUNT, true,
                    config.on_open_session_switcher);
  draw_quick_action("Commands", "Commands", ICON_MD_SEARCH, true,
                    config.on_open_command_palette);

  // 4. Proposals & Workspace
  ImGui::Separator();
  ImGui::TextDisabled("%s", tr("Proposals & Workspace"));

  const std::string inbox_label =
      config.proposal_inbox_count > 0
          ? absl::StrFormat(
                "%s Proposals Inbox (%d)###RootSwitcherProposalsInbox",
                ICON_MD_INBOX, config.proposal_inbox_count)
          : absl::StrFormat("%s Proposals Inbox###RootSwitcherProposalsInbox",
                            ICON_MD_INBOX);
  if (ImGui::MenuItem(inbox_label.c_str(), nullptr, false,
                      config.proposal_inbox_available)) {
    if (config.on_open_proposals_inbox) {
      config.on_open_proposals_inbox();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "RootWorkspaceSwitcherPopup/Action:ProposalsInbox", "menuitem",
      ImGui::GetItemID(), "",
      {.label = "Proposals Inbox",
       .window_name = kRootWorkspaceSwitcherPopupId,
       .enabled = config.proposal_inbox_available});
  if (!config.proposal_inbox_available &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tr("Open a project to view Proposals Inbox"));
  }

  if (config.proposal_workbench_available || config.proposal_workbench_open) {
    const std::string workbench_label =
        absl::StrFormat("%s Proposal Workbench###RootSwitcherProposalWorkbench",
                        ICON_MD_RATE_REVIEW);
    if (ImGui::MenuItem(workbench_label.c_str(), nullptr,
                        config.proposal_workbench_open)) {
      if (config.on_toggle_proposal_workbench) {
        config.on_toggle_proposal_workbench();
      }
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "RootWorkspaceSwitcherPopup/Action:ProposalWorkbench", "menuitem",
        ImGui::GetItemID(), "",
        {.label = "Proposal Workbench",
         .window_name = kRootWorkspaceSwitcherPopupId});
  }

  const std::string activity_label = absl::StrFormat(
      "%s %s###RootSwitcherToggleActivityBar", ICON_MD_VIEW_SIDEBAR,
      config.sidebar_visible ? tr("Hide Activity Bar")
                             : tr("Show Activity Bar"));
  if (ImGui::MenuItem(activity_label.c_str())) {
    if (config.on_toggle_activity_bar) {
      config.on_toggle_activity_bar();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "RootWorkspaceSwitcherPopup/Action:ToggleActivityBar", "menuitem",
      ImGui::GetItemID(), "",
      {.label =
           config.sidebar_visible ? "Hide Activity Bar" : "Show Activity Bar",
       .window_name = kRootWorkspaceSwitcherPopupId});

  const std::string browser_label = absl::StrFormat(
      "%s %s###RootSwitcherWindowBrowser", ICON_MD_APPS, tr("Window Browser"));
  if (ImGui::MenuItem(browser_label.c_str())) {
    if (config.on_open_window_browser) {
      config.on_open_window_browser();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "RootWorkspaceSwitcherPopup/Action:WindowBrowser", "menuitem",
      ImGui::GetItemID(), "",
      {.label = "Window Browser",
       .window_name = kRootWorkspaceSwitcherPopupId});

  const std::string dashboard_label =
      absl::StrFormat("%s %s###RootSwitcherProjectDashboard", ICON_MD_DASHBOARD,
                      tr("Project Dashboard"));
  if (ImGui::MenuItem(dashboard_label.c_str())) {
    if (config.on_open_project_dashboard) {
      config.on_open_project_dashboard();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "RootWorkspaceSwitcherPopup/Action:ProjectDashboard", "menuitem",
      ImGui::GetItemID(), "",
      {.label = "Project Dashboard",
       .window_name = kRootWorkspaceSwitcherPopupId});

  const std::string rom_library_label =
      absl::StrFormat("%s %s###RootSwitcherRomLibrary", ICON_MD_LIBRARY_BOOKS,
                      tr("ROM Library"));
  if (ImGui::MenuItem(rom_library_label.c_str())) {
    if (config.on_open_rom_library) {
      config.on_open_rom_library();
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "RootWorkspaceSwitcherPopup/Action:RomLibrary", "menuitem",
      ImGui::GetItemID(), "",
      {.label = "ROM Library", .window_name = kRootWorkspaceSwitcherPopupId});

  ImGui::EndPopup();
}

void StatusBar::Draw() {
  if (!enabled_) {
    return;
  }

  const ImGuiViewport* viewport = ImGui::GetMainViewport();

  // Position at very bottom of viewport, above the safe area (home indicator).
  // The dockspace is already reduced by GetBottomLayoutOffset() in controller.cc.
  const float bar_height = GetHeight();
  const float bottom_safe = gui::LayoutHelpers::GetSafeAreaInsets().bottom;
  const float bar_y =
      viewport->WorkPos.y + viewport->WorkSize.y - bar_height - bottom_safe;
  const bool touch_mode = gui::LayoutHelpers::IsTouchDevice();
  const ImVec2 panel_padding =
      touch_mode ? gui::ScaledSize(14.0f, 7.0f) : gui::ScaledSize(8.0f, 4.0f);
  const ImVec2 panel_spacing =
      touch_mode ? gui::ScaledSize(12.0f, 0.0f) : gui::ScaledSize(8.0f, 0.0f);

  // Status bar background - slightly elevated surface
  ImVec4 bar_bg = gui::GetSurfaceContainerVec4();
  ImVec4 bar_border = gui::GetOutlineVec4();

  ImGuiWindowFlags extra_flags =
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus |
      ImGuiWindowFlags_NoBringToFrontOnFocus;

  ImGui::SetNextWindowViewport(viewport->ID);
  gui::StyleVarGuard min_size_guard(ImGuiStyleVar_WindowMinSize,
                                    ImVec2(1.0f, 1.0f));
  gui::FixedPanel bar("##StatusBar", ImVec2(viewport->WorkPos.x, bar_y),
                      ImVec2(viewport->WorkSize.x, bar_height),
                      {.bg = bar_bg,
                       .border = bar_border,
                       .padding = panel_padding,
                       .spacing = panel_spacing,
                       .border_size = 1.0f,
                       .rounding = 0.0f},
                      extra_flags);

  const float font_size =
      ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f;
  const float inner_h =
      std::max(font_size, bar_height - panel_padding.y * 2.0f);
  const float button_pad_y =
      std::clamp((inner_h - font_size) * 0.5f, 0.0f, gui::ScaledPx(3.0f));
  const float button_pad_x = std::max(gui::ScaledPx(6.0f), font_size * 0.45f);

  if (bar) {
    // Left section: Root Switcher | ROM | DirtyScope | Session | Editor | Cursor | Selection | Custom
    DrawRootWorkspaceSwitcherSegment(button_pad_x, button_pad_y);
    DrawSeparator();
    {
      gui::StyleVarGuard align_pad(ImGuiStyleVar_FramePadding,
                                   ImVec2(button_pad_x, button_pad_y));
      ImGui::AlignTextToFramePadding();
    }
    DrawRomSegment();

    if (has_dirty_scope_) {
      DrawSeparator();
      DrawDirtyScopeSegment();
    }

    if (total_sessions_ > 1) {
      DrawSeparator();
      DrawSessionSegment();
    }

    if (proposal_inbox_count_ >= 0 && proposal_inbox_action_.on_click) {
      DrawSeparator();
      const ImVec4 proposals_color = proposal_inbox_count_ > 0
                                         ? gui::GetPrimaryVec4()
                                         : gui::GetTextSecondaryVec4();
      ImGui::BeginGroup();
      gui::ColoredTextF(proposals_color, "%s Proposals", ICON_MD_INBOX);
      ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
      {
        gui::ScopedTabularFont tabular;
        gui::ColoredTextF(proposals_color, "(%d)", proposal_inbox_count_);
      }
      ImGui::EndGroup();
      ApplySegmentInteraction(proposal_inbox_action_);
    }

    // Skip duplicating the active editor when the Root Workspace Switcher
    // button already shows that category. Keep SetActiveEditor / Clear /
    // has_active_editor_for_test() behavior unchanged for StatusBarContextTest.
    const bool switcher_already_shows_editor =
        has_active_editor_ && !active_editor_.empty() &&
        active_editor_ != "Dashboard" &&
        active_editor_ == root_switcher_.active_category;
    if (has_active_editor_ && !switcher_already_shows_editor) {
      DrawSeparator();
      DrawActiveEditorSegment();
    }

    if (has_notification_) {
      DrawSeparator();
      DrawNotificationSegment();
    }

    // Middle section: Editor context (cursor, selection)
    if (has_cursor_) {
      DrawSeparator();
      DrawCursorSegment();
    }

    if (has_selection_) {
      DrawSeparator();
      DrawSelectionSegment();
    }

    // Custom segments (Room / Map / Drawer / …)
    DrawCustomSegments();

    // Right section: Workflow, Agent, Zoom, Mode, Annotate UI (right-aligned)
    const bool show_ui_annotate = static_cast<bool>(ui_annotate_callback_) ||
                                  ui_annotate_active_ ||
                                  ui_annotate_saved_count_ > 0;
    const std::string annotate_visible_label =
        show_ui_annotate
            ? (ui_annotate_saved_count_ > 0
                   ? absl::StrFormat("%s Annotate UI (%d)",
                                     ICON_MD_HIGHLIGHT_ALT,
                                     ui_annotate_saved_count_)
                   : std::string(ICON_MD_HIGHLIGHT_ALT " Annotate UI"))
            : std::string{};
    const float sep_w = ImGui::CalcTextSize("|").x + panel_spacing.x * 2.0f;

    float right_section_width = 0.0f;
    int right_item_count = 0;
    auto add_right_width = [&](float w) {
      if (right_item_count > 0) {
        right_section_width += sep_w;
      }
      right_section_width += w;
      ++right_item_count;
    };

    if (build_status_.visible) {
      add_right_width(WorkflowStatusWidth(build_status_, ICON_MD_BUILD));
    }
    if (run_status_.visible) {
      add_right_width(WorkflowStatusWidth(run_status_, ICON_MD_PLAY_ARROW));
    }
    if (has_agent_) {
      std::string agent_label =
          agent_model_.empty() ? agent_provider_ : agent_model_;
      if (agent_label.empty()) {
        agent_label = "Agent";
      }
      const size_t max_len = 20;
      if (agent_label.size() > max_len) {
        agent_label = agent_label.substr(0, max_len - 3) + "...";
      }
      const std::string label =
          std::string(ICON_MD_SMART_TOY " ") + agent_label;
      add_right_width(ImGui::CalcTextSize(label.c_str()).x +
                      button_pad_x * 2.0f);
    }
    float zoom_width = 0.0f;
    if (has_zoom_) {
      zoom_width = MeasureZoomSegmentWidth(
          zoom_options_.label_override.empty()
              ? absl::StrFormat(
                    "%d%%", static_cast<int>(std::lround(zoom_level_ * 100.0f)))
              : zoom_options_.label_override);
      add_right_width(zoom_width);
    }
    if (has_mode_) {
      add_right_width(ImGui::CalcTextSize(editor_mode_.c_str()).x);
    }
    float annotate_btn_width = 0.0f;
    if (show_ui_annotate) {
      annotate_btn_width =
          ImGui::CalcTextSize(annotate_visible_label.c_str()).x +
          button_pad_x * 2.0f;
      add_right_width(annotate_btn_width);
    }

    EnsureBuildIdentityLoaded();
    float build_chip_width = 0.0f;
    if (show_build_chip_) {
      const std::string build_chip_label =
          EnsureBuildState().identity.FormatChip();
      build_chip_width =
          ImGui::CalcTextSize(build_chip_label.c_str()).x + button_pad_x * 2.0f;
      add_right_width(build_chip_width);
    }

    if (right_section_width > 0.0f) {
      const ImGuiWindow* bar_window = ImGui::GetCurrentWindow();
      const float left_end_x =
          bar_window ? (bar_window->DC.CursorPosPrevLine.x - bar_window->Pos.x)
                     : 0.0f;
      const float window_w = ImGui::GetWindowWidth();
      // Clamp so right-aligned chips never overwrite the left strip on narrow
      // viewports. Prefer the ideal right edge; slide left content's end when
      // needed (viewport-equivalent: WorkPos.x + WorkSize.x - padding - width).
      const float right_start_x =
          std::max(left_end_x + panel_spacing.x,
                   window_w - panel_padding.x - right_section_width);
      const bool full_right_fits =
          right_start_x + right_section_width <=
          window_w - panel_padding.x + gui::ScaledPx(1.0f);

      if (full_right_fits) {
        ImGui::SameLine(right_start_x);

        bool drew_any_right = false;
        auto draw_right_sep = [&]() {
          if (drew_any_right) {
            DrawSeparator();
          }
          drew_any_right = true;
        };

        if (build_status_.visible) {
          draw_right_sep();
          DrawProjectWorkflowSegment(build_status_, ICON_MD_BUILD);
        }

        if (run_status_.visible) {
          draw_right_sep();
          DrawProjectWorkflowSegment(run_status_, ICON_MD_PLAY_ARROW);
        }

        if (has_agent_) {
          draw_right_sep();
          DrawAgentSegment(button_pad_x, button_pad_y);
        }

        if (has_zoom_) {
          draw_right_sep();
          DrawZoomSegment();
        }

        if (has_mode_) {
          draw_right_sep();
          DrawModeSegment();
        }

        if (show_ui_annotate) {
          draw_right_sep();
          DrawUiAnnotateSegment(button_pad_x, button_pad_y);
        }

        if (show_build_chip_) {
          draw_right_sep();
          DrawBuildIdentityChip(button_pad_x, button_pad_y);
        }
      } else {
        // Keep the editing control reachable when the whole group won't fit.
        const float available =
            window_w - panel_padding.x - left_end_x - panel_spacing.x;
        const bool zoom = has_zoom_ && zoom_width <= available;
        const float remaining = available - (zoom ? zoom_width + sep_w : 0.0f);
        const bool annotate =
            show_ui_annotate && annotate_btn_width <= remaining;
        const bool build =
            !annotate && show_build_chip_ && build_chip_width <= remaining;
        const float secondary = annotate ? annotate_btn_width
                                : build  ? build_chip_width
                                         : 0.0f;
        if (zoom || annotate || build) {
          const float width = (zoom ? zoom_width : 0.0f) + secondary +
                              (zoom && secondary > 0.0f ? sep_w : 0.0f);
          ImGui::SameLine(window_w - panel_padding.x - width);
          if (zoom) {
            DrawZoomSegment();
            if (annotate || build)
              DrawSeparator();
          }
          if (annotate)
            DrawUiAnnotateSegment(button_pad_x, button_pad_y);
          else if (build)
            DrawBuildIdentityChip(button_pad_x, button_pad_y);
        }
      }
    }

    if (request_this_build_popover_) {
      request_this_build_popover_ = false;
      RefreshBuildChangelog();
      ImGui::OpenPopup("##ThisBuildPopover");
    }
    this_build_popover_open_ = ImGui::IsPopupOpen("##ThisBuildPopover");
    if (this_build_popover_open_) {
      DrawThisBuildPopover(this_build_chip_min_x_, this_build_chip_min_y_,
                           this_build_chip_max_x_, this_build_chip_max_y_);
    }
  }
}

void StatusBar::DrawRootWorkspaceSwitcherSegment(float button_pad_x,
                                                 float button_pad_y) {
  const float font_size =
      ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f;
  const std::string visible_label =
      BuildRootSwitcherButtonLabel(root_switcher_);
  const std::string button_id = visible_label + "###RootWorkspaceSwitcherBtn";

  {
    gui::StyleVarGuard btn_vars({
        {ImGuiStyleVar_FramePadding, ImVec2(button_pad_x, button_pad_y)},
        {ImGuiStyleVar_FrameRounding,
         std::max(gui::ScaledPx(4.0f), font_size * 0.25f)},
    });
    gui::StyleColorGuard btn_colors({
        {ImGuiCol_Button, gui::GetSurfaceContainerHighVec4()},
        {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_ButtonActive, gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_Text, gui::GetOnSurfaceVec4()},
    });
    if (ImGui::Button(button_id.c_str())) {
      ImGui::OpenPopup(kRootWorkspaceSwitcherPopupId);
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "StatusBar/Button:RootWorkspaceSwitcher", "button", ImGui::GetItemID(),
        "Root workspace switcher",
        {.label = visible_label, .window_name = "##StatusBar"});
  }

  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    ImGui::SetTooltip(
        "%s", tr("Switch editor, dungeon workflow, or workspace tools"));
  }

  if (ImGui::IsPopupOpen(kRootWorkspaceSwitcherPopupId)) {
    const ImVec2 btn_min = ImGui::GetItemRectMin();
    const ImVec2 btn_max = ImGui::GetItemRectMax();
    PrepareRootWorkspaceSwitcherPopupPosition(btn_min.x, btn_min.y, btn_max.x,
                                              btn_max.y);
    DrawRootWorkspaceSwitcherPopup(root_switcher_);
  }
}

void StatusBar::DrawUiAnnotateSegment(float button_pad_x, float button_pad_y) {
  const float font_size =
      ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f;
  const std::string visible_label =
      ui_annotate_saved_count_ > 0
          ? absl::StrFormat("%s Annotate UI (%d)", ICON_MD_HIGHLIGHT_ALT,
                            ui_annotate_saved_count_)
          : std::string(ICON_MD_HIGHLIGHT_ALT " Annotate UI");
  const std::string button_id = visible_label + "###StatusBarAnnotateUi";

  const ImVec4 active_bg = gui::GetPrimaryVec4();
  const ImVec4 active_text =
      gui::TextColorForFill(active_bg, gui::GetOnPrimaryVec4());
  const ImVec4 idle_text = ui_annotate_saved_count_ > 0
                               ? gui::GetOnSurfaceVec4()
                               : gui::GetTextSecondaryVec4();

  {
    gui::StyleVarGuard btn_vars({
        {ImGuiStyleVar_FramePadding, ImVec2(button_pad_x, button_pad_y)},
        {ImGuiStyleVar_FrameRounding,
         std::max(gui::ScaledPx(4.0f), font_size * 0.25f)},
    });
    gui::StyleColorGuard btn_colors({
        {ImGuiCol_Button,
         ui_annotate_active_ ? active_bg : gui::GetSurfaceContainerHighVec4()},
        {ImGuiCol_ButtonHovered, ui_annotate_active_
                                     ? active_bg
                                     : gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_ButtonActive, ui_annotate_active_
                                    ? active_bg
                                    : gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_Text, ui_annotate_active_ ? active_text : idle_text},
    });
    if (ImGui::Button(button_id.c_str())) {
      if (ui_annotate_callback_) {
        ui_annotate_callback_();
      }
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "StatusBar/Button:AnnotateUi", "button", ImGui::GetItemID(),
        "Annotate a UI region",
        {.label = visible_label, .window_name = "##StatusBar"});
  }

  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    ImGui::SetTooltip(
        "%s", tr("Annotate a UI region to copy/save structured feedback for "
                 "agents"));
  }
}

StatusBar::ThisBuildState& StatusBar::EnsureBuildState() {
  if (!this_build_) {
    this_build_ = std::make_unique<ThisBuildState>();
  }
  return *this_build_;
}

void StatusBar::SetBuildIdentityOverrides(const std::string& executable_path,
                                          const std::string& build_info_path,
                                          const std::string& changes_path,
                                          const std::string& env_channel) {
  auto& state = EnsureBuildState();
  util::BuildIdentityOptions opts;
  if (!executable_path.empty()) {
    opts.executable_path = std::filesystem::path(executable_path);
  }
  if (!build_info_path.empty()) {
    opts.build_info_path = std::filesystem::path(build_info_path);
  }
  if (!changes_path.empty()) {
    opts.changes_path = std::filesystem::path(changes_path);
  }
  if (!env_channel.empty()) {
    opts.env_channel = env_channel;
  }
  state.options = std::move(opts);
  state.identity_loaded = false;
  state.changelog_loaded = false;
}

std::string StatusBar::BuildIdentityChipText() {
  EnsureBuildIdentityLoaded();
  return EnsureBuildState().identity.FormatChip();
}

std::string StatusBar::BuildIdentitySummaryText() {
  EnsureBuildIdentityLoaded();
  return EnsureBuildState().identity.FormatSummary();
}

void StatusBar::EnsureBuildIdentityLoaded() {
  auto& state = EnsureBuildState();
  if (!state.identity_loaded) {
    state.identity = util::ResolveBuildIdentity(state.options);
    state.identity_loaded = true;
  }
}

void StatusBar::RefreshBuildChangelog() {
  EnsureBuildIdentityLoaded();
  auto& state = EnsureBuildState();
  state.changelog = util::ReadBuildChangelog(state.options);
  state.changelog_loaded = true;
}

void StatusBar::DrawBuildIdentityChip(float button_pad_x, float button_pad_y) {
  EnsureBuildIdentityLoaded();
  const auto& identity = EnsureBuildState().identity;
  const float font_size =
      ImGui::GetFontSize() > 0.0f ? ImGui::GetFontSize() : 13.0f;
  const std::string chip_label = identity.FormatChip();
  const std::string button_id = chip_label + "###StatusBarBuildIdentity";

  {
    gui::StyleVarGuard btn_vars({
        {ImGuiStyleVar_FramePadding, ImVec2(button_pad_x, button_pad_y)},
        {ImGuiStyleVar_FrameRounding,
         std::max(gui::ScaledPx(4.0f), font_size * 0.25f)},
    });
    gui::StyleColorGuard btn_colors({
        {ImGuiCol_Button, this_build_popover_open_
                              ? gui::GetSurfaceContainerHighestVec4()
                              : gui::GetSurfaceContainerHighVec4()},
        {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighestVec4()},
        {ImGuiCol_ButtonActive, gui::GetPrimaryVec4()},
        {ImGuiCol_Text, gui::GetOnSurfaceVec4()},
    });
    if (ImGui::Button(button_id.c_str())) {
      RefreshBuildChangelog();
      ImGui::OpenPopup("##ThisBuildPopover");
    }
    const ImVec2 item_min = ImGui::GetItemRectMin();
    const ImVec2 item_max = ImGui::GetItemRectMax();
    this_build_chip_min_x_ = item_min.x;
    this_build_chip_min_y_ = item_min.y;
    this_build_chip_max_x_ = item_max.x;
    this_build_chip_max_y_ = item_max.y;

    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "StatusBar/Button:BuildIdentity", "button", ImGui::GetItemID(),
        "This build identity and release notes",
        {.label = chip_label, .window_name = "##StatusBar"});
  }

  if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
    ImGui::SetTooltip("%s\n%s", identity.FormatSummary().c_str(),
                      tr("Click for build metadata and What changed notes"));
  }
}

void StatusBar::DrawThisBuildPopover(float anchor_min_x, float anchor_min_y,
                                     float anchor_max_x, float anchor_max_y) {
  EnsureBuildIdentityLoaded();
  auto& state = EnsureBuildState();
  if (!state.changelog_loaded) {
    RefreshBuildChangelog();
  }
  const auto& identity = state.identity;
  const auto& changelog = state.changelog;

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImVec2 work_pos = vp ? vp->WorkPos : ImVec2(0.0f, 0.0f);
  const ImVec2 work_size = vp ? vp->WorkSize : ImGui::GetIO().DisplaySize;
  const float pop_w =
      std::min(gui::ScaledPx(420.0f), std::max(260.0f, work_size.x - 16.0f));
  const float pop_h =
      std::min(gui::ScaledPx(280.0f), std::max(180.0f, work_size.y - 16.0f));
  const float pad = gui::ScaledPx(8.0f);

  float ref_max_x = anchor_max_x;
  float ref_min_y = anchor_min_y;
  float ref_max_y = anchor_max_y;
  if (anchor_max_x <= anchor_min_x) {
    const ImVec2 win_pos = ImGui::GetWindowPos();
    const ImVec2 win_size = ImGui::GetWindowSize();
    ref_max_x = win_pos.x + win_size.x - pad;
    ref_min_y = win_pos.y;
    ref_max_y = win_pos.y + win_size.y;
  }

  const float min_x = work_pos.x + pad;
  const float max_x = std::max(min_x, work_pos.x + work_size.x - pop_w - pad);
  const float pos_x = std::clamp(ref_max_x - pop_w, min_x, max_x);
  const float min_y = work_pos.y + pad;
  float pos_y = ref_min_y - gui::ScaledPx(6.0f) - pop_h;
  if (pos_y < min_y) {
    const float max_y = std::max(min_y, work_pos.y + work_size.y - pop_h - pad);
    pos_y = std::min(ref_max_y + gui::ScaledPx(6.0f), max_y);
  }

  ImGui::SetNextWindowPos(ImVec2(pos_x, pos_y), ImGuiCond_Appearing);
  ImGui::SetNextWindowSize(ImVec2(pop_w, pop_h), ImGuiCond_Appearing);

  gui::StyleColorGuard popup_colors({
      {ImGuiCol_PopupBg, gui::GetSurfaceContainerVec4()},
      {ImGuiCol_Text, gui::GetOnSurfaceVec4()},
  });
  if (!ImGui::BeginPopup("##ThisBuildPopover")) {
    return;
  }

  ImGui::TextUnformatted(tr("This build"));
  ImGui::SameLine();
  {
    gui::ScopedTabularFont tabular;
    gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s",
                      identity.VersionWithSha().c_str());
  }
  ImGui::Separator();

  if (gui::BeginThemedTabBar("##ThisBuildTabs")) {
    if (ImGui::BeginTabItem(tr("Build"))) {
      ImGui::Spacing();
      gui::DrawAlignedTabularReadout(nullptr, tr("Version:"),
                                     identity.version.c_str());
      gui::DrawAlignedTabularReadout(nullptr, tr("Commit:"),
                                     identity.git_sha.c_str());
      ImGui::Text(tr("Channel: %s"), identity.channel.c_str());
      gui::DrawAlignedTabularReadout(nullptr, tr("Built:"),
                                     identity.built_at.c_str());
      if (!identity.branch.empty()) {
        ImGui::Text(tr("Branch: %s"), identity.branch.c_str());
      }
      if (!identity.build_preset.empty()) {
        ImGui::Text(tr("Preset: %s"), identity.build_preset.c_str());
      }
      if (!identity.dirty.empty()) {
        ImGui::Text(tr("Dirty: %s"), identity.dirty.c_str());
      }
      if (!identity.build_info_path.empty()) {
        gui::TextWrapScope wrap_scope(0.0f);
        gui::ColoredTextF(gui::GetTextSecondaryVec4(), "BUILD_INFO: %s",
                          identity.build_info_path.c_str());
      }
      ImGui::Spacing();
      if (gui::ThemedButton(tr("Copy Build ID"))) {
        ImGui::SetClipboardText(identity.FormatSummary().c_str());
      }
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(tr("What changed"))) {
      ImGui::Spacing();
      if (changelog.found && !changelog.source_path.empty()) {
        gui::TextWrapScope wrap_scope(0.0f);
        gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s",
                          changelog.source_path.c_str());
      }
      const float child_h = gui::ScaledPx(170.0f);
      if (ImGui::BeginChild("##ThisBuildChanges", ImVec2(0.0f, child_h),
                            ImGuiChildFlags_Borders)) {
        gui::TextWrapScope wrap_scope(0.0f);
        ImGui::TextUnformatted(changelog.text.c_str());
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }

    gui::EndThemedTabBar();
  }

  ImGui::EndPopup();
}

void StatusBar::DrawAgentSegment(float button_pad_x, float button_pad_y) {
  std::string label = agent_model_.empty() ? agent_provider_ : agent_model_;
  if (label.empty()) {
    label = "Agent";
  }
  const size_t max_len = 20;
  if (label.size() > max_len) {
    label = label.substr(0, max_len - 3) + "...";
  }
  std::string button_label = std::string(ICON_MD_SMART_TOY " ") + label;

  ImVec4 text_color =
      agent_active_ ? gui::GetPrimaryVec4() : gui::GetTextSecondaryVec4();
  gui::StyleVarGuard agent_vars(ImGuiStyleVar_FramePadding,
                                ImVec2(button_pad_x, button_pad_y));
  gui::StyleColorGuard agent_colors({
      {ImGuiCol_Text, text_color},
      {ImGuiCol_Button, gui::GetSurfaceContainerHighVec4()},
      {ImGuiCol_ButtonHovered, gui::GetSurfaceContainerHighestVec4()},
  });
  if (gui::ThemedButton(button_label.c_str())) {
    if (agent_toggle_callback_) {
      agent_toggle_callback_();
    }
  }

  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();
    ImGui::Text(tr("%s Agent"), ICON_MD_SMART_TOY);
    ImGui::TextDisabled(tr("Provider: %s"), agent_provider_.empty()
                                                ? "mock"
                                                : agent_provider_.c_str());
    ImGui::TextDisabled(tr("Model: %s"), agent_model_.empty()
                                             ? "not set"
                                             : agent_model_.c_str());
    ImGui::TextDisabled(tr("Toggle chat panel"));
    ImGui::EndTooltip();
  }
}

void StatusBar::DrawProjectWorkflowSegment(const ProjectWorkflowStatus& status,
                                           const char* default_icon) {
  const std::string display =
      status.summary.empty() ? status.label : status.summary;
  gui::ColoredTextF(WorkflowStatusColor(status.state), "%s %s",
                    WorkflowStatusIcon(status, default_icon), display.c_str());

  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();
    ImGui::Text("%s", status.label.c_str());
    if (!status.summary.empty()) {
      ImGui::TextDisabled("%s", status.summary.c_str());
    }
    if (!status.detail.empty()) {
      ImGui::Separator();
      ImGui::TextWrapped("%s", status.detail.c_str());
    }
    if (!status.output_tail.empty()) {
      ImGui::Separator();
      ImGui::TextWrapped("%s", status.output_tail.c_str());
    }
    ImGui::EndTooltip();
  }
}

void StatusBar::DrawRomSegment() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  if (rom_ && rom_->is_loaded()) {
    // ROM name
    gui::ColoredTextF(ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s %s",
                      ICON_MD_DESCRIPTION, rom_->short_name().c_str());

    // Dirty indicator
    if (rom_->dirty()) {
      ImGui::SameLine();
      gui::ColoredText(ICON_MD_FIBER_MANUAL_RECORD,
                       gui::ConvertColorToImVec4(theme.warning));

      if (ImGui::IsItemHovered()) {
        if (has_dirty_scope_ && !dirty_scope_options_.tooltip.empty()) {
          ImGui::SetTooltip("%s", dirty_scope_options_.tooltip.c_str());
        } else {
          ImGui::SetTooltip(tr("Unsaved changes"));
        }
      }
    }
  } else {
    gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s No ROM loaded",
                      ICON_MD_DESCRIPTION);
  }
}

void StatusBar::DrawSessionSegment() {
  if (!session_display_name_.empty()) {
    gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s %s", ICON_MD_LAYERS,
                      session_display_name_.c_str());
  } else {
    ImGui::BeginGroup();
    gui::AlignIconLabelBaseline(ICON_MD_LAYERS, nullptr,
                                gui::SemanticColor::OnSurfaceVariant,
                                /*align_to_frame_padding=*/false);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    {
      gui::ScopedTabularFont tabular;
      gui::ColoredTextF(gui::GetTextSecondaryVec4(), "S%zu/%zu",
                        session_id_ + 1, total_sessions_);
    }
    ImGui::EndGroup();
  }

  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Session %zu of %zu"), session_id_ + 1,
                      total_sessions_);
  }
}

void StatusBar::DrawActiveEditorSegment() {
  gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s %s", ICON_MD_EDIT,
                    active_editor_.c_str());
  ApplySegmentInteraction(active_editor_options_);
  if (active_editor_options_.tooltip.empty() &&
      !active_editor_options_.on_click && ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Active editor"));
  }
}

void StatusBar::DrawDirtyScopeSegment() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::ColoredTextF(gui::ConvertColorToImVec4(theme.warning), "%s %s",
                    ICON_MD_WARNING_AMBER, dirty_scope_.c_str());
  ApplySegmentInteraction(dirty_scope_options_);
}

void StatusBar::DrawNotificationSegment() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  std::string display = notification_;
  constexpr size_t kMaxChars = 96;
  if (display.size() > kMaxChars) {
    display = display.substr(0, kMaxChars - 3) + "...";
  }
  gui::ColoredTextF(gui::ConvertColorToImVec4(theme.warning), "%s %s",
                    ICON_MD_WARNING, display.c_str());
  if (!notification_options_.tooltip.empty() ||
      notification_options_.on_click) {
    ApplySegmentInteraction(notification_options_);
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", notification_.c_str());
  }
}

void StatusBar::DrawCursorSegment() {
  const std::string label = cursor_label_ + ":";
  ImGui::BeginGroup();
  gui::AlignIconLabelBaseline(nullptr, label.c_str(),
                              gui::SemanticColor::OnSurfaceVariant,
                              /*align_to_frame_padding=*/false);
  ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
  {
    gui::ScopedTabularFont tabular;
    gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%d, %d", cursor_x_,
                      cursor_y_);
  }
  ImGui::EndGroup();
  ApplySegmentInteraction(cursor_options_);
}

void StatusBar::DrawSelectionSegment() {
  if (selection_width_ > 0 && selection_height_ > 0) {
    ImGui::BeginGroup();
    gui::AlignIconLabelBaseline(ICON_MD_SELECT_ALL, nullptr,
                                gui::SemanticColor::OnSurfaceVariant,
                                /*align_to_frame_padding=*/false);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    {
      gui::ScopedTabularFont tabular;
      gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%d (%dx%d)",
                        selection_count_, selection_width_, selection_height_);
    }
    ImGui::EndGroup();
  } else if (selection_count_ > 0) {
    ImGui::BeginGroup();
    gui::AlignIconLabelBaseline(ICON_MD_SELECT_ALL, nullptr,
                                gui::SemanticColor::OnSurfaceVariant,
                                /*align_to_frame_padding=*/false);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    {
      gui::ScopedTabularFont tabular;
      gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%d", selection_count_);
    }
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    gui::ColoredText(tr("selected"), gui::GetTextSecondaryVec4());
    ImGui::EndGroup();
  }
}

void StatusBar::DrawZoomSegment() {
  int zoom_percent = static_cast<int>(std::lround(zoom_level_ * 100.0f));
  ImGui::BeginGroup();
  gui::AlignIconLabelBaseline(ICON_MD_ZOOM_IN, nullptr,
                              gui::SemanticColor::OnSurfaceVariant,
                              /*align_to_frame_padding=*/false);
  ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
  {
    gui::ScopedTabularFont tabular;
    if (!zoom_options_.label_override.empty()) {
      gui::ColoredText(zoom_options_.label_override.c_str(),
                       gui::GetTextSecondaryVec4());
    } else {
      gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%d%%", zoom_percent);
    }
  }
  ImGui::EndGroup();

  // When no explicit tooltip is configured, fall back to the legacy zoom
  // readout so existing behavior is preserved.
  if (zoom_options_.tooltip.empty() && !zoom_options_.on_click) {
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Zoom: %d%%"), zoom_percent);
    }
  } else {
    ApplySegmentInteraction(zoom_options_);
  }
}

void StatusBar::DrawModeSegment() {
  gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s", editor_mode_.c_str());
  ApplySegmentInteraction(mode_options_);
}

void StatusBar::DrawCustomSegments() {
  for (const auto& segment : custom_segments_) {
    DrawSeparator();
    if (segment.options.on_click && !segment.options.label_override.empty()) {
      if (ImGui::SmallButton(segment.options.label_override.c_str())) {
        segment.options.on_click();
      }
      gui::AutoRegisterLastItem("button", segment.key.c_str());
      ImGui::SetItemTooltip("%s", segment.options.tooltip.c_str());
      continue;
    }
    if (IsTabularStatusValue(segment.value)) {
      const std::string key_label = segment.key + ":";
      ImGui::BeginGroup();
      gui::AlignIconLabelBaseline(nullptr, key_label.c_str(),
                                  gui::SemanticColor::OnSurfaceVariant,
                                  /*align_to_frame_padding=*/false);
      ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
      {
        gui::ScopedTabularFont tabular;
        gui::ColoredText(segment.value.c_str(), gui::GetTextSecondaryVec4());
      }
      ImGui::EndGroup();
    } else {
      gui::ColoredTextF(gui::GetTextSecondaryVec4(), "%s: %s",
                        segment.key.c_str(), segment.value.c_str());
    }
    ApplySegmentInteraction(segment.options);
  }
}

void StatusBar::DrawSeparator() {
  ImGui::SameLine();
  gui::ColoredText("|", gui::GetOutlineVec4());
  ImGui::SameLine();
}

}  // namespace editor
}  // namespace yaze
