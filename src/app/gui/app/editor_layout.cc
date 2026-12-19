#define IMGUI_DEFINE_MATH_OPERATORS

#include <algorithm>
#include <cfloat>
#include <functional>
#include "util/i18n/tr.h"

#include "app/gui/app/editor_layout.h"

#include "absl/strings/str_format.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/automation/widget_measurement.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {

namespace {

struct MonitorWorkRect {
  ImVec2 pos{0.0f, 0.0f};
  ImVec2 size{0.0f, 0.0f};
  bool valid = false;
};

MonitorWorkRect ResolveAnchorWorkArea(const ImGuiViewport* main_vp) {
  if (main_vp != nullptr && main_vp->WorkSize.x > 1.0f &&
      main_vp->WorkSize.y > 1.0f) {
    return {main_vp->WorkPos, main_vp->WorkSize, true};
  }
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x > 1.0f && display.y > 1.0f) {
    return {ImVec2(0.0f, 0.0f), display, true};
  }
  return {};
}

// Resolve the monitor work area with the greatest overlap with [pos, pos+size],
// or the nearest monitor if the window is completely off-screen. Enables free
// multi-monitor dragging for detached OS windows while recovering windows that
// became stranded after unplugging an external display.
MonitorWorkRect ResolveBestMonitorWorkArea(const ImVec2& pos,
                                           const ImVec2& size,
                                           const ImGuiViewport* fallback_vp) {
  const bool viewports_enabled =
      (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0;
  if (viewports_enabled) {
    const ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    const ImGuiPlatformMonitor* best_overlap_mon = nullptr;
    float best_overlap = 0.0f;
    const ImGuiPlatformMonitor* nearest_mon = nullptr;
    float best_dist_sq = FLT_MAX;

    for (int i = 0; i < platform_io.Monitors.Size; ++i) {
      const ImGuiPlatformMonitor& mon = platform_io.Monitors[i];
      if (mon.WorkSize.x <= 1.0f || mon.WorkSize.y <= 1.0f) {
        continue;
      }
      const float x0 = std::max(pos.x, mon.WorkPos.x);
      const float y0 = std::max(pos.y, mon.WorkPos.y);
      const float x1 = std::min(pos.x + size.x, mon.WorkPos.x + mon.WorkSize.x);
      const float y1 = std::min(pos.y + size.y, mon.WorkPos.y + mon.WorkSize.y);
      if (x1 > x0 && y1 > y0) {
        const float area = (x1 - x0) * (y1 - y0);
        if (area > best_overlap) {
          best_overlap = area;
          best_overlap_mon = &mon;
        }
      } else {
        float dx = 0.0f;
        if (pos.x + size.x < mon.WorkPos.x) {
          dx = mon.WorkPos.x - (pos.x + size.x);
        } else if (pos.x > mon.WorkPos.x + mon.WorkSize.x) {
          dx = pos.x - (mon.WorkPos.x + mon.WorkSize.x);
        }
        float dy = 0.0f;
        if (pos.y + size.y < mon.WorkPos.y) {
          dy = mon.WorkPos.y - (pos.y + size.y);
        } else if (pos.y > mon.WorkPos.y + mon.WorkSize.y) {
          dy = pos.y - (mon.WorkPos.y + mon.WorkSize.y);
        }
        const float dist_sq = dx * dx + dy * dy;
        if (dist_sq < best_dist_sq) {
          best_dist_sq = dist_sq;
          nearest_mon = &mon;
        }
      }
    }
    if (const ImGuiPlatformMonitor* chosen =
            best_overlap_mon ? best_overlap_mon : nearest_mon) {
      return {chosen->WorkPos, chosen->WorkSize, true};
    }
  }
  return ResolveAnchorWorkArea(fallback_vp);
}

bool IsDockNodeUsableForDocking(const ImGuiDockNode* node, int current_frame) {
  if (node == nullptr) {
    return false;
  }
  // Newly DockBuilder-split child nodes have LastFrameAlive == -1 until their
  // next DockNodeUpdate; allow them while their root dockspace is alive.
  const ImGuiDockNode* root =
      node->ParentNode != nullptr
          ? ImGui::DockNodeGetRootNode(const_cast<ImGuiDockNode*>(node))
          : node;
  const bool root_alive =
      root != nullptr &&
      (root->LastFrameAlive == 0 || root->LastFrameAlive >= current_frame - 2);
  const bool alive =
      node->LastFrameAlive == 0 ||
      (node->LastFrameAlive < 0 && node->ParentNode != nullptr && root_alive) ||
      node->LastFrameAlive >= current_frame - 2;
  return alive && (!node->IsFloatingNode() || node->IsDockSpace());
}

bool IsUsableDockTarget(ImGuiID dock_id) {
  if (dock_id == 0 || ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  return IsDockNodeUsableForDocking(ImGui::DockBuilderGetNode(dock_id),
                                    ImGui::GetFrameCount());
}

ImGuiID FindFallbackMainDockId() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return 0;
  }
  const int current_frame = ctx->FrameCount;
  ImGuiID central_candidate = 0;
  ImGuiID dockspace_candidate = 0;
  ImGuiID leaf_candidate = 0;
  for (const ImGuiStoragePair& entry : ctx->DockContext.Nodes.Data) {
    auto* node = static_cast<ImGuiDockNode*>(entry.val_p);
    if (!IsDockNodeUsableForDocking(node, current_frame) ||
        node->IsFloatingNode()) {
      continue;
    }
    if (node->IsDockSpace() && node->IsRootNode()) {
      if (ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(node->ID)) {
        return central->ID;
      }
      if (dockspace_candidate == 0) {
        dockspace_candidate = node->ID;
      }
    }
    if (central_candidate == 0 && node->IsCentralNode()) {
      central_candidate = node->ID;
    }
    if (leaf_candidate == 0 && node->IsLeafNode()) {
      leaf_candidate = node->ID;
    }
  }
  if (central_candidate != 0) {
    return central_candidate;
  }
  if (dockspace_candidate != 0) {
    return dockspace_candidate;
  }
  return leaf_candidate;
}

}  // namespace

ImGuiWindowFlags NativeDetachedTitleBarFlags(const char* window_name) {
#if defined(__APPLE__) && defined(YAZE_USE_SDL3_GPU)
  // A detach request is not enough. Retain the title until the platform owns
  // this window's decorated viewport.
  if (ImGui::GetCurrentContext() &&
      (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)) {
    const auto* window = ImGui::FindWindowByName(window_name);
    const auto* viewport = window ? window->Viewport : nullptr;
    if (window && window->ViewportOwned && window->DockId == 0 && viewport &&
        viewport != ImGui::GetMainViewport() &&
        viewport->PlatformWindowCreated && viewport->PlatformHandleRaw &&
        !(viewport->Flags & ImGuiViewportFlags_NoDecoration)) {
      return ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;
    }
  }
#else
  (void)window_name;
#endif
  return ImGuiWindowFlags_None;
}

// ============================================================================
// PanelWindow Static Variables (for duplicate rendering detection)
// ============================================================================
int PanelWindow::last_frame_count_ = 0;
std::vector<std::string> PanelWindow::panels_begun_this_frame_;
bool PanelWindow::duplicate_detected_ = false;
std::string PanelWindow::duplicate_panel_name_;

// ============================================================================
// Toolset Implementation
// ============================================================================

void Toolset::Begin() {
  // Ultra-compact toolbar with minimal padding
  toolbar_var_guard_.emplace(std::initializer_list<StyleVarGuard::Entry>{
      {ImGuiStyleVar_FramePadding, ImVec2(4, 2)},
      {ImGuiStyleVar_ItemSpacing, ImVec2(3, 3)},
      {ImGuiStyleVar_WindowPadding, ImVec2(6, 4)}});

  // Don't use BeginGroup - it causes stretching. Just use direct layout.
  in_toolbar_ = true;
  button_count_ = 0;
  current_line_width_ = 0.0f;
}

void Toolset::End() {
  // End the current line
  ImGui::NewLine();

  toolbar_var_guard_.reset();
  ImGui::Separator();
  in_toolbar_ = false;
  current_line_width_ = 0.0f;
}

void Toolset::BeginModeGroup() {
  // Compact inline mode buttons without child window to avoid scroll issues
  // Just use a simple colored background rect
  mode_group_color_guard_.emplace(ImGuiCol_ChildBg,
                                  ImVec4(0.15f, 0.15f, 0.17f, 0.5f));

  // Use a frameless child with exact button height to avoid scrolling
  const float button_size = 28.0f;  // Smaller buttons to match toolbar height
  const float padding = 4.0f;
  const int num_buttons = 2;
  const float item_spacing = ImGui::GetStyle().ItemSpacing.x;

  float total_width = (num_buttons * button_size) +
                      ((num_buttons - 1) * item_spacing) + (padding * 2);

  ImGui::BeginChild("##ModeGroup", ImVec2(total_width, button_size + padding),
                    ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar);

  // Store for button sizing
  mode_group_button_size_ = button_size;
}

bool Toolset::ModeButton(const char* icon, bool selected, const char* tooltip) {
  std::optional<StyleColorGuard> sel_guard;
  if (selected) {
    sel_guard.emplace(ImGuiCol_Button, GetAccentColor());
  }

  // Use smaller buttons that fit the toolbar height
  float size = mode_group_button_size_ > 0 ? mode_group_button_size_ : 28.0f;
  bool clicked = ImGui::Button(icon, ImVec2(size, size));

  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }

  ImGui::SameLine();
  button_count_++;

  return clicked;
}

void Toolset::EndModeGroup() {
  ImGui::EndChild();
  mode_group_color_guard_.reset();
  ImGui::SameLine();
  AddSeparator();
}

void Toolset::AddSeparator() {
  // Use a proper separator that doesn't stretch
  ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
  ImGui::SameLine();
}

void Toolset::AddRomBadge(uint8_t version, std::function<void()> on_upgrade) {
  RomVersionBadge(
      version == 0xFF ? "Vanilla" : absl::StrFormat("v%d", version).c_str(),
      version == 0xFF);

  if (on_upgrade && (version == 0xFF || version < 3)) {
    ImGui::SameLine(0, 2);  // Tighter spacing
    if (ImGui::SmallButton(ICON_MD_UPGRADE)) {
      on_upgrade();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Upgrade to ZSCustomOverworld v3"));
    }
  }

  ImGui::SameLine();
}

bool Toolset::AddProperty(const char* icon, const char* label, uint8_t* value,
                          std::function<void()> on_change) {
  ImGui::Text("%s", icon);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(55);

  bool changed = InputHexByte(label, value);
  if (changed && on_change) {
    on_change();
  }

  ImGui::SameLine();
  return changed;
}

bool Toolset::AddProperty(const char* icon, const char* label, uint16_t* value,
                          std::function<void()> on_change) {
  ImGui::Text("%s", icon);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(70);

  bool changed = InputHexWord(label, value);
  if (changed && on_change) {
    on_change();
  }

  ImGui::SameLine();
  return changed;
}

bool Toolset::AddCombo(const char* icon, int* current,
                       const char* const items[], int count) {
  ImGui::Text("%s", icon);
  ImGui::SameLine(0, 2);         // Reduce spacing between icon and combo
  ImGui::SetNextItemWidth(100);  // Slightly narrower for better fit

  bool changed = ImGui::Combo("##combo", current, items, count);
  ImGui::SameLine();

  return changed;
}

bool Toolset::AddToggle(const char* icon, bool* state, const char* tooltip) {
  bool result = ToggleIconButton(icon, icon, state, tooltip);
  ImGui::SameLine();
  return result;
}

bool Toolset::AddAction(const char* icon, const char* tooltip) {
  bool clicked = ImGui::SmallButton(icon);

  // Register for test automation
  if (ImGui::GetItemID() != 0 && tooltip) {
    std::string button_path = absl::StrFormat("ToolbarAction:%s", tooltip);
    WidgetIdRegistry::Instance().RegisterWidget(button_path, "button",
                                                ImGui::GetItemID(), tooltip);
  }

  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }

  ImGui::SameLine();
  return clicked;
}

bool Toolset::BeginCollapsibleSection(const char* label, bool* p_open) {
  ImGui::NewLine();  // Start on new line
  bool is_open = ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_None);
  if (p_open)
    *p_open = is_open;
  in_section_ = is_open;
  return is_open;
}

void Toolset::EndCollapsibleSection() {
  in_section_ = false;
}

void Toolset::AddV3StatusBadge(uint8_t version,
                               std::function<void()> on_settings) {
  if (version >= 3 && version != 0xFF) {
    StatusBadge("v3 Active", ButtonType::Success);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_TUNE " Settings") && on_settings) {
      on_settings();
    }
  } else {
    StatusBadge("v3 Available", ButtonType::Default);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_UPGRADE " Upgrade")) {
      ImGui::OpenPopup("UpgradeROMVersion");
    }
  }
  ImGui::SameLine();
}

bool Toolset::AddUsageStatsButton(const char* tooltip) {
  bool clicked = ImGui::SmallButton(ICON_MD_ANALYTICS " Usage");
  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
  ImGui::SameLine();
  return clicked;
}

// ============================================================================
// PanelWindow Implementation
// ============================================================================

PanelWindow::PanelWindow(const char* title, const char* icon)
    : title_(title), icon_(icon ? icon : ""), default_size_(400, 300) {
  UpdateWindowName();
}

PanelWindow::PanelWindow(const char* title, const char* icon, bool* p_open)
    : title_(title), icon_(icon ? icon : ""), default_size_(400, 300) {
  p_open_ = p_open;
  UpdateWindowName();
}

void PanelWindow::SetDefaultSize(float width, float height) {
  default_size_ = ImVec2(width, height);
  default_size_set_ = true;
}

void PanelWindow::SetPosition(Position pos) {
  position_ = pos;
}

void PanelWindow::SetStableId(const std::string& stable_id) {
  stable_id_ = stable_id;
  UpdateWindowName();
}

void PanelWindow::AddHeaderButton(const char* icon, const char* tooltip,
                                  std::function<void()> callback) {
  header_buttons_.push_back({icon, tooltip, callback});
}

bool PanelWindow::Begin(bool* p_open, const NativePlacement* native_placement) {
  // Check visibility flag first - if provided and false, don't show the panel
  if (p_open && !*p_open) {
    imgui_begun_ = false;
    return false;
  }

  // === DEBUG: Track duplicate rendering ===
  int current_frame = ImGui::GetFrameCount();
  if (current_frame != last_frame_count_) {
    // New frame - reset tracking
    last_frame_count_ = current_frame;
    panels_begun_this_frame_.clear();
    duplicate_detected_ = false;
    duplicate_panel_name_.clear();
  }

  // Check if this panel was already begun this frame
  for (const auto& panel_name : panels_begun_this_frame_) {
    if (panel_name == window_name_) {
      duplicate_detected_ = true;
      duplicate_panel_name_ = window_name_;
      // Log the duplicate detection
      fprintf(stderr,
              "[PanelWindow] DUPLICATE DETECTED: '%s' Begin() called twice in "
              "frame %d\n",
              window_name_.c_str(), current_frame);
      break;
    }
  }
  panels_begun_this_frame_.push_back(window_name_);
  // === END DEBUG ===

  // Handle icon-collapsed state
  if (icon_collapsible_ && collapsed_to_icon_) {
    DrawFloatingIconButton();
    imgui_begun_ = false;
    return false;
  }

  const ImGuiViewport* main_vp = ImGui::GetMainViewport();
  const ImVec2 main_work_size =
      main_vp ? main_vp->WorkSize : ImGui::GetIO().DisplaySize;
  const float cur_font_size =
      ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f
          ? ImGui::GetFontSize()
          : 13.0f;
  const ViewportLayoutState viewport_state =
      ResolveActiveViewportLayoutState(main_work_size, cur_font_size);

  const auto* existing_before_begin =
      ImGui::FindWindowByName(window_name_.c_str());
  if (existing_before_begin != nullptr && existing_before_begin->DockId != 0 &&
      existing_before_begin->DockNode != nullptr) {
    last_dock_id_ = existing_before_begin->DockId;
  }

  const bool force_undock = force_undock_;
  force_undock_ = false;
  const bool force_dock = force_dock_ && !force_undock;
  const ImGuiID force_dock_target = force_dock_target_id_;
  force_dock_ = false;
  force_dock_target_id_ = 0;

  if (force_undock) {
    ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    if (!native_placement && !viewport_state.tiling_wm_mode &&
        (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)) {
      ImGuiWindowClass popout_class;
      popout_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
      ImGui::SetNextWindowClass(&popout_class);
    }
  } else if (force_dock) {
    ImGuiID target_dock =
        force_dock_target != 0 ? force_dock_target : last_dock_id_;
    if (!IsUsableDockTarget(target_dock)) {
      target_dock = FindFallbackMainDockId();
    }
    if (target_dock != 0) {
      if (!viewport_state.tiling_wm_mode && main_vp != nullptr) {
        ImGui::SetNextWindowViewport(main_vp->ID);
      }
      ImGui::SetNextWindowDockID(target_dock, ImGuiCond_Always);
      ImGui::SetNextWindowFocus();
    }
  }

  ImGuiWindowFlags flags = ImGuiWindowFlags_None;

  // Apply headless mode
  if (headless_) {
    flags |= ImGuiWindowFlags_NoTitleBar;
    flags |= ImGuiWindowFlags_NoCollapse;
  }

  // Restore the ImGui title on the first redock frame.
  if (!force_dock &&
      ((native_placement && native_placement->dock_id.value_or(0) == 0) ||
       (existing_before_begin && existing_before_begin->DockId == 0 &&
        existing_before_begin->ViewportOwned))) {
    flags |= NativeDetachedTitleBarFlags(window_name_.c_str());
  }

  // Control docking
  if (!docking_allowed_) {
    flags |= ImGuiWindowFlags_NoDocking;
  }

  // Prevent persisting window settings (position, size, docking state)
  if (!save_settings_) {
    flags |= ImGuiWindowFlags_NoSavedSettings;
  }

  const bool was_first_draw = first_draw_;

  // In tiling WM mode (yabai), keep floating utility windows constrained inside
  // the main tiled viewport rather than popping out into external OS windows.
  if (viewport_state.tiling_wm_mode && main_vp != nullptr) {
    ImGui::SetNextWindowViewport(main_vp->ID);
    const auto* existing = ImGui::FindWindowByName(window_name_.c_str());
    const bool already_docked = existing != nullptr && existing->DockId != 0;
    const bool requesting_dock =
        force_dock ||
        (native_placement && native_placement->dock_id.value_or(0) != 0);
    if (!already_docked && !requesting_dock) {
      const ImVec2 max_sheet(std::max(180.0f, main_vp->WorkSize.x * 0.96f),
                             std::max(140.0f, main_vp->WorkSize.y * 0.96f));
      const ImVec2 min_sheet(std::min(160.0f, max_sheet.x),
                             std::min(120.0f, max_sheet.y));
      ImGui::SetNextWindowSizeConstraints(min_sheet, max_sheet);
    }
  }

  // Set initial position and usable clamped size relative to the active
  // viewport's WorkPos/WorkSize so floating panels open on the same monitor
  // as the main workspace and never require immediate resizing.
  const MonitorWorkRect anchor_work = ResolveAnchorWorkArea(main_vp);
  if (first_draw_) {
    const ImVec2 work_pos = anchor_work.valid ? anchor_work.pos : ImVec2(0, 0);
    const ImVec2 work_size =
        anchor_work.valid ? anchor_work.size : ImGui::GetIO().DisplaySize;
    ImVec2 initial_size = default_size_;
    ImVec2 start_offset = start_offset_;
    const bool touch_device = LayoutHelpers::IsTouchDevice() ||
                              viewport_state.ShouldPreferTouchMetrics();

    if (touch_device) {
      ImVec2 min_size(work_size.x * 0.65f, work_size.y * 0.55f);
      ImVec2 max_size(work_size.x * 0.96f, work_size.y * 0.92f);
      ImVec2 desired =
          default_size_set_
              ? ImVec2(default_size_.x * 1.2f, default_size_.y * 1.2f)
              : ImVec2(work_size.x * 0.9f, work_size.y * 0.82f);
      initial_size.x = std::clamp(desired.x, min_size.x, max_size.x);
      initial_size.y = std::clamp(desired.y, min_size.y, max_size.y);

      if (!start_offset_set_) {
        const size_t hash = std::hash<std::string>{}(window_name_);
        const float step = 18.0f;
        start_offset.x += step * static_cast<float>(hash % 5);
        start_offset.y += step * static_cast<float>((hash / 5) % 5);
      }
    } else if (work_size.x > 1.0f && work_size.y > 1.0f) {
      const float max_w = std::max(240.0f, work_size.x * 0.92f);
      const float max_h = std::max(180.0f, work_size.y * 0.90f);
      initial_size.x = std::min(initial_size.x, max_w);
      initial_size.y = std::min(initial_size.y, max_h);
    }

    ImVec2 initial_position;
    switch (position_) {
      case Position::Right:
        initial_position = {work_pos.x + work_size.x - initial_size.x - 10.0f,
                            work_pos.y + 30.0f};
        break;
      case Position::Left:
      case Position::Top:
        initial_position = {work_pos.x + 10.0f, work_pos.y + 30.0f};
        break;
      case Position::Bottom:
        initial_position = {work_pos.x + 10.0f,
                            work_pos.y + work_size.y - initial_size.y - 10.0f};
        break;
      case Position::Center:
        initial_position = {work_pos.x + (work_size.x - initial_size.x) * 0.5f,
                            work_pos.y + (work_size.y - initial_size.y) * 0.5f};
        break;
      case Position::Floating:
      case Position::Free:
        initial_position = {work_pos.x + (work_size.x - initial_size.x) * 0.5f,
                            work_pos.y + work_size.y * 0.25f};
        break;
    }
    ImVec2 target_pos = initial_position + start_offset;
    if (work_size.x > 1.0f && work_size.y > 1.0f) {
      const float max_x =
          std::max(work_pos.x, work_pos.x + work_size.x - initial_size.x);
      const float max_y =
          std::max(work_pos.y, work_pos.y + work_size.y - initial_size.y);
      target_pos.x = std::clamp(target_pos.x, work_pos.x, max_x);
      target_pos.y = std::clamp(target_pos.y, work_pos.y, max_y);
    }
    // An accepted SetNextWindowPos tells ImGui to undock, even when the
    // same Begin requests a dock node. The manager recreates us each frame.
    const auto* previous_window = ImGui::FindWindowByName(window_name_.c_str());
    const bool requested_dock =
        force_dock ||
        (native_placement && native_placement->dock_id.value_or(0) != 0);
    const bool already_docked = previous_window && previous_window->DockId != 0;
    if (!requested_dock && (!already_docked || force_undock)) {
      ImGui::SetNextWindowPos(target_pos, ImGuiCond_FirstUseEver);
    }
    ImGui::SetNextWindowSize(
        initial_size, force_undock ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
    first_draw_ = false;
  }

  if (force_undock && !was_first_draw) {
    // Explicit undock requests restore a usable floating workbench size.
    if (default_size_set_) {
      const ImVec2 clamped(
          std::min(default_size_.x, std::max(280.0f, main_work_size.x * 0.90f)),
          std::min(default_size_.y,
                   std::max(200.0f, main_work_size.y * 0.88f)));
      ImGui::SetNextWindowSize(clamped, ImGuiCond_Always);
    } else if (existing_before_begin != nullptr &&
               existing_before_begin->DockId != 0) {
      const ImVec2 restored(
          std::clamp(main_work_size.x * 0.60f, 480.0f, 960.0f),
          std::clamp(main_work_size.y * 0.68f, 360.0f, 720.0f));
      ImGui::SetNextWindowSize(restored, ImGuiCond_Always);
    }
  }

  if (native_placement) {
    ImGuiWindowClass window_class;
    window_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    if (native_placement->focus) {
      ImGui::SetNextWindowFocus();
    } else {
      flags |= ImGuiWindowFlags_NoFocusOnAppearing;
      window_class.ViewportFlagsOverrideSet |=
          ImGuiViewportFlags_NoFocusOnAppearing;
    }
    ImGui::SetNextWindowClass(&window_class);
    if (native_placement->dock_id.has_value()) {
      ImGui::SetNextWindowDockID(*native_placement->dock_id, ImGuiCond_Always);
      if (*native_placement->dock_id == 0 && !native_placement->frame) {
        const MonitorWorkRect target_mon = ResolveBestMonitorWorkArea(
            anchor_work.pos, anchor_work.size, main_vp);
        const ImVec2 mon_pos = target_mon.valid ? target_mon.pos : ImVec2(0, 0);
        const ImVec2 mon_size =
            target_mon.valid ? target_mon.size : ImGui::GetIO().DisplaySize;
        // Wrap cascade slot so detaching multiple views stays on-screen.
        const int wrapped_slot =
            std::max(0, native_placement->cascade_slot) % 6;
        const float offset = 36.0f + 56.0f * static_cast<float>(wrapped_slot);
        // An editor canvas without a size preference needs a useful viewport
        // on first detach, rather than the generic compact panel size.
        const ImVec2 preferred =
            default_size_set_ ? default_size_ : ImVec2(900.0f, 660.0f);
        const ImVec2 size(std::min(preferred.x, mon_size.x * 0.85f),
                          std::min(preferred.y, mon_size.y * 0.85f));
        const float max_x =
            std::max(mon_pos.x, mon_pos.x + mon_size.x - size.x);
        const float max_y =
            std::max(mon_pos.y, mon_pos.y + mon_size.y - size.y);
        const ImVec2 pos(std::clamp(mon_pos.x + offset, mon_pos.x, max_x),
                         std::clamp(mon_pos.y + offset, mon_pos.y, max_y));
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
      }
    }
    if (native_placement->frame) {
      const auto& [x, y, width, height] = *native_placement->frame;
      ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    }
  }

  // Modern panel styling
  panel_var_guard_.emplace(std::initializer_list<StyleVarGuard::Entry>{
      {ImGuiStyleVar_WindowRounding, 8.0f},
      {ImGuiStyleVar_WindowPadding, ImVec2(kWindowPadding, kWindowPadding)}});
  panel_color_guard_.emplace(std::initializer_list<StyleColorGuard::Entry>{
      {ImGuiCol_TitleBg, GetThemeColor(ImGuiCol_TitleBg)},
      {ImGuiCol_TitleBgActive, GetAccentColor()}});

  // Use p_open parameter if provided, otherwise use stored p_open_
  bool* actual_p_open = p_open ? p_open : p_open_;

  // If closable is false, don't pass p_open (removes X button)
  bool visible = ImGui::Begin(window_name_.c_str(),
                              closable_ ? actual_p_open : nullptr, flags);

  // Mark that ImGui::Begin() was called - End() must always be called now
  imgui_begun_ = true;

  // Update dock / pop-out state even if this tab is not currently selected so
  // background docked tabs preserve their remembered DockId.
  if (ImGuiWindow* current_window = ImGui::GetCurrentWindow()) {
    if (current_window->DockNode != nullptr && current_window->DockId != 0) {
      last_dock_id_ = current_window->DockId;
      is_popped_out_ = false;
    } else {
      is_popped_out_ = (current_window->DockId == 0);
    }
  }

  // Draw custom header buttons if visible
  if (visible) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window && !window->DockNode && !window->Collapsed) {
      const MonitorWorkRect clamp_rect = ResolveBestMonitorWorkArea(
          window->Pos, window->Size,
          window->Viewport ? window->Viewport : ImGui::GetMainViewport());
      const bool dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
                            ImGui::IsWindowHovered(
                                ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
      if (!dragging && clamp_rect.valid) {
        constexpr float kMinVisible = 48.0f;
        const auto clamp = LayoutHelpers::ClampWindowToRect(
            window->Pos, window->Size, clamp_rect.pos, clamp_rect.size,
            kMinVisible);
        if (clamp.clamped) {
          ImGui::SetWindowPos(clamp.pos, ImGuiCond_Always);
        }
      }
    }
    DrawHeaderButtons();
  }

  // Register panel window for test automation
  if (ImGui::GetCurrentWindow() && ImGui::GetCurrentWindow()->ID != 0) {
    std::string panel_path = absl::StrFormat("PanelWindow:%s", title_.c_str());
    WidgetIdRegistry::Instance().RegisterWidget(
        panel_path, "window", ImGui::GetCurrentWindow()->ID,
        absl::StrFormat("Editor panel: %s", title_.c_str()));
  }

  return visible;
}

void PanelWindow::End() {
  // Only call ImGui::End() and pop styles if ImGui::Begin() was called
  if (imgui_begun_) {
    // Check if window was focused this frame
    focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);

    ImGui::End();
    panel_color_guard_.reset();
    panel_var_guard_.reset();
    imgui_begun_ = false;
  }
}

void PanelWindow::Focus() {
  // Set window focus using ImGui's focus system
  ImGui::SetWindowFocus(window_name_.c_str());
  focused_ = true;
}

void PanelWindow::DrawFloatingIconButton() {
  // Draw a small floating button with the icon
  ImGui::SetNextWindowPos(saved_icon_pos_, ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(50, 50));

  ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse;

  std::string icon_window_name = window_name_ + "##IconCollapsed";

  if (ImGui::Begin(icon_window_name.c_str(), nullptr, flags)) {
    // Draw icon button
    if (ImGui::Button(icon_.c_str(), ImVec2(40, 40))) {
      collapsed_to_icon_ = false;  // Expand back to full window
    }

    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Expand %s"), title_.c_str());
    }

    // Allow dragging the icon
    if (ImGui::IsWindowHovered() &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
      ImVec2 mouse_delta = ImGui::GetIO().MouseDelta;
      saved_icon_pos_.x += mouse_delta.x;
      saved_icon_pos_.y += mouse_delta.y;
    }
  }
  ImGui::End();
}

void PanelWindow::DrawHeaderButtons() {
  if (headless_ ||
      (!popout_toggleable_ && !pinnable_ && header_buttons_.empty())) {
    return;
  }
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (window == nullptr || window->SkipItems) {
    return;
  }

  struct HeaderAction {
    std::string id;
    std::string icon;
    std::string tooltip;
    bool active = false;
    std::function<void()> on_click;
  };
  std::vector<HeaderAction> actions;
  actions.reserve(header_buttons_.size() + 2);

  for (size_t i = 0; i < header_buttons_.size(); ++i) {
    actions.push_back({absl::StrFormat("##hdr_custom_%zu", i),
                       header_buttons_[i].icon, header_buttons_[i].tooltip,
                       false, header_buttons_[i].callback});
  }
  if (pinnable_) {
    actions.push_back({"##hdr_pin", ICON_MD_PUSH_PIN,
                       pinned_ ? "Unpin panel" : "Pin across editors", pinned_,
                       [this]() {
                         pinned_ = !pinned_;
                         if (on_pin_changed_) {
                           on_pin_changed_(pinned_);
                         }
                       }});
  }
  if (popout_toggleable_) {
    actions.push_back(
        {"##hdr_popout",
         is_popped_out_ ? ICON_MD_CALL_MERGE : ICON_MD_OPEN_IN_NEW,
         is_popped_out_ ? "Dock back into main window"
                        : "Pop out into separate window",
         is_popped_out_, [this]() {
           if (on_popout_toggled_) {
             on_popout_toggled_(!is_popped_out_);
           } else if (is_popped_out_) {
             RequestForceDock(last_dock_id_);
           } else {
             RequestForceUndock();
           }
         }});
  }

  if (actions.empty()) {
    return;
  }

  const bool has_imgui_title_bar =
      window->DockNode == nullptr &&
      (window->Flags & ImGuiWindowFlags_NoTitleBar) == 0 &&
      window->TitleBarHeight > 0.0f;

  if (has_imgui_title_bar) {
    // Draw buttons directly inside the floating ImGui title bar (left of Close).
    const ImRect title_rect = window->TitleBarRect();
    const float btn_size = std::max(14.0f, window->TitleBarHeight - 4.0f);
    const float spacing = 2.0f;
    const float right_inset = (closable_ && p_open_ != nullptr)
                                  ? (window->TitleBarHeight + 2.0f)
                                  : 4.0f;
    const float min_left = title_rect.Min.x + window->TitleBarHeight * 2.0f;
    const float btn_y =
        title_rect.Min.y + (title_rect.GetHeight() - btn_size) * 0.5f;

    float right_edge = title_rect.Max.x - right_inset;
    ImGui::PushClipRect(title_rect.Min, title_rect.Max, false);
    const auto& theme = ThemeManager::Get().GetCurrentTheme();
    const ImVec4 active_fill = GetAccentColor();
    const ImVec4 hover_fill = ConvertColorToImVec4(theme.button_hovered);
    const ImVec4 text_col = ConvertColorToImVec4(theme.text_primary);
    const ImVec4 bg_col = ConvertColorToImVec4(theme.background);

    for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
      const float x0 = right_edge - btn_size;
      if (x0 < min_left) {
        break;
      }
      const ImRect bb(ImVec2(x0, btn_y),
                      ImVec2(x0 + btn_size, btn_y + btn_size));
      const ImGuiID id = window->GetID(it->id.c_str());
      if (ImGui::ItemAdd(bb, id)) {
        bool hovered = false;
        bool held = false;
        const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
        if (it->active || hovered) {
          const ImVec4 fill = it->active ? active_fill : hover_fill;
          window->DrawList->AddRectFilled(bb.Min, bb.Max,
                                          ImGui::GetColorU32(fill), 4.0f);
        }
        const ImVec2 glyph_size = ImGui::CalcTextSize(it->icon.c_str());
        const ImVec2 glyph_pos(bb.Min.x + (btn_size - glyph_size.x) * 0.5f,
                               bb.Min.y + (btn_size - glyph_size.y) * 0.5f);
        const ImVec4 fg = it->active
                              ? TextColorForFill(active_fill, text_col, bg_col)
                              : text_col;
        window->DrawList->AddText(glyph_pos, ImGui::GetColorU32(fg),
                                  it->icon.c_str());
        if (hovered && !it->tooltip.empty()) {
          ImGui::SetTooltip("%s", it->tooltip.c_str());
        }
        if (pressed && it->on_click) {
          it->on_click();
        }
      }
      right_edge = x0 - spacing;
    }
    ImGui::PopClipRect();
    return;
  }

  // Docked tabs, auto-hidden tab bars (like the main Overworld/Dungeon
  // canvases), and non-popped-out windows keep Pin / Pop Out controls in
  // WindowSidebar so canvas toolbars never lose vertical space to an
  // in-content button row. Only popped-out OS viewports without an ImGui
  // title bar render the compact top-right Dock Back strip inside content.
  if (window->DockNode != nullptr || !is_popped_out_) {
    return;
  }

  const float btn_size = ImGui::GetFrameHeight();
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float total_w =
      actions.size() * btn_size +
      (actions.size() > 1 ? (actions.size() - 1) * spacing : 0.0f);
  const float avail_x = ImGui::GetContentRegionAvail().x;
  if (avail_x > total_w) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail_x - total_w);
  }

  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  const ImVec4 active_col = GetAccentColor();
  const ImVec4 surface_col = ConvertColorToImVec4(theme.surface);
  const ImVec4 text_col = ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg_col = ConvertColorToImVec4(theme.background);

  for (size_t i = 0; i < actions.size(); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    const auto& action = actions[i];
    const ImVec4 fill = action.active ? active_col : surface_col;
    StyleColorGuard guard(
        {{ImGuiCol_Button, fill},
         {ImGuiCol_Text, action.active
                             ? TextColorForFill(active_col, text_col, bg_col)
                             : text_col}});
    const std::string btn_label = action.icon + action.id;
    if (CenteredIconButton(btn_label.c_str(), btn_size) && action.on_click) {
      action.on_click();
    }
    if (!action.tooltip.empty() &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("%s", action.tooltip.c_str());
    }
  }
  ImGui::Separator();
}

void PanelWindow::UpdateWindowName() {
  std::string label = icon_.empty() ? title_ : icon_ + " " + title_;
  if (!stable_id_.empty()) {
    window_name_ = label + "##" + stable_id_;
  } else {
    window_name_ = label;
  }
}

// ============================================================================
// EditorLayout Implementation
// ============================================================================

void EditorLayout::Begin() {
  toolbar_.Begin();
  in_layout_ = true;
}

void EditorLayout::End() {
  toolbar_.End();
  in_layout_ = false;
}

void EditorLayout::BeginMainCanvas() {
  // Main canvas takes remaining space
  ImGui::BeginChild("##MainCanvas", ImVec2(0, 0), ImGuiChildFlags_None);
}

void EditorLayout::EndMainCanvas() {
  ImGui::EndChild();
}

void EditorLayout::RegisterPanel(PanelWindow* panel) {
  panels_.push_back(panel);
}

}  // namespace gui
}  // namespace yaze
