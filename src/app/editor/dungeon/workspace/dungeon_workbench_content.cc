#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_selector.h"
#include "app/editor/dungeon/dungeon_selection_snapshot.h"
#include "app/editor/dungeon/inspectors/door_editor_content.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/editor/dungeon/selectors/object_selector_content.h"
#include "app/editor/dungeon/ui/window/custom_collision_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_entrances_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_map_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/dungeon/ui/window/item_editor_panel.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"
#include "app/editor/dungeon/ui/window/water_fill_panel.h"
#include "app/editor/dungeon/ui/workbench/dungeon_workbench_chrome.h"
#include "app/editor/dungeon/widgets/dungeon_status_bar.h"
#include "app/editor/dungeon/widgets/dungeon_workbench_toolbar.h"
#include "app/editor/dungeon/workspace/dungeon_pit_damage_view_model.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_inspector_helpers.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_layout.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/system/session/user_settings.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/overlay_scrim.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/features.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {

namespace {

float ClampWorkbenchPaneWidth(float desired_width, float min_width,
                              float max_width) {
  return std::clamp(desired_width, min_width, std::max(min_width, max_width));
}

constexpr float kCompactLeftSidebarMinWidth = 224.0f;
constexpr float kCompactRightSidebarMinWidth = 272.0f;
constexpr float kCompactLeftSidebarScale = 0.72f;
constexpr float kCompactRightSidebarScale = 0.84f;
float GetCompactSidebarWidth(bool right_sidebar, float min_sidebar_width) {
  const float scaled_floor = min_sidebar_width * 0.85f;
  const float base_floor = right_sidebar ? kCompactRightSidebarMinWidth
                                         : kCompactLeftSidebarMinWidth;
  return std::max(
      std::min(base_floor, scaled_floor),
      min_sidebar_width * (right_sidebar ? kCompactRightSidebarScale
                                         : kCompactLeftSidebarScale));
}

DungeonWorkbenchTestRect CaptureLastItemRectForTesting() {
  DungeonWorkbenchTestRect rect;
  rect.visible = true;
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  rect.min_x = min.x;
  rect.min_y = min.y;
  rect.max_x = max.x;
  rect.max_y = max.y;
  return rect;
}

}  // namespace

DungeonWorkbenchToolRequestTarget ResolveDungeonWorkbenchToolRequestTarget(
    bool standalone_window_open) {
  return standalone_window_open
             ? DungeonWorkbenchToolRequestTarget::kStandaloneWindow
             : DungeonWorkbenchToolRequestTarget::kEmbeddedInspector;
}

DungeonWorkbenchResponsiveLayout ResolveDungeonWorkbenchResponsiveLayout(
    float total_width, float min_canvas_width, float min_sidebar_width,
    float splitter_width, bool want_left, bool want_right) {
  DungeonWorkbenchResponsiveLayout result;
  result.show_left = want_left;
  result.show_right = want_right;

  auto required_width = [&](bool left, bool right, bool compact_left,
                            bool compact_right) {
    float required = min_canvas_width;
    required +=
        left ? (compact_left ? GetCompactSidebarWidth(false, min_sidebar_width)
                             : min_sidebar_width)
             : 0.0f;
    required +=
        right ? (compact_right ? GetCompactSidebarWidth(true, min_sidebar_width)
                               : min_sidebar_width)
              : 0.0f;
    if (left) {
      required += splitter_width;
    }
    if (right) {
      required += splitter_width;
    }
    return required;
  };

  if (result.show_left &&
      total_width <
          required_width(result.show_left, result.show_right, false, false)) {
    result.compact_left = true;
  }
  if (result.show_right &&
      total_width < required_width(result.show_left, result.show_right,
                                   result.compact_left, false)) {
    result.compact_right = true;
  }
  // Keep the entrance selector, object browser, and room navigation available
  // when only one pane fits. Toolbar pane toggles still allow either alone.
  if (result.show_right &&
      total_width < required_width(result.show_left, result.show_right,
                                   result.compact_left, result.compact_right)) {
    result.show_right = false;
    result.compact_right = false;
  }
  if (result.show_left &&
      total_width < required_width(result.show_left, result.show_right,
                                   result.compact_left, result.compact_right)) {
    result.show_left = false;
    result.compact_left = false;
  }

  return result;
}

DungeonWorkbenchPaneLayout ResolveDungeonWorkbenchPaneLayout(
    float total_width, float min_canvas_width, float min_sidebar_width,
    float splitter_width, float stored_left_width, float stored_right_width,
    bool want_left, bool want_right, bool honor_left_in_compact,
    bool honor_right_in_compact) {
  DungeonWorkbenchPaneLayout layout;
  layout.responsive = ResolveDungeonWorkbenchResponsiveLayout(
      total_width, min_canvas_width, min_sidebar_width, splitter_width,
      want_left, want_right);

  const float compact_left_width =
      GetCompactSidebarWidth(false, min_sidebar_width);
  const float compact_right_width =
      GetCompactSidebarWidth(true, min_sidebar_width);
  layout.min_left_width =
      layout.responsive.compact_left ? compact_left_width : min_sidebar_width;
  layout.min_right_width =
      layout.responsive.compact_right ? compact_right_width : min_sidebar_width;

  float left_width =
      layout.responsive.show_left
          ? ((layout.responsive.compact_left && !honor_left_in_compact)
                 ? compact_left_width
                 : stored_left_width)
          : 0.0f;
  float right_width =
      layout.responsive.show_right
          ? ((layout.responsive.compact_right && !honor_right_in_compact)
                 ? compact_right_width
                 : stored_right_width)
          : 0.0f;

  const float max_left_width =
      total_width - right_width - min_canvas_width -
      (layout.responsive.show_left ? splitter_width : 0.0f) -
      (layout.responsive.show_right ? splitter_width : 0.0f);
  const float max_right_width =
      total_width - left_width - min_canvas_width -
      (layout.responsive.show_left ? splitter_width : 0.0f) -
      (layout.responsive.show_right ? splitter_width : 0.0f);
  if (layout.responsive.show_left) {
    left_width = ClampWorkbenchPaneWidth(
        left_width, layout.min_left_width,
        std::max(layout.min_left_width, max_left_width));
  } else {
    left_width = 0.0f;
  }
  if (layout.responsive.show_right) {
    right_width = ClampWorkbenchPaneWidth(
        right_width, layout.min_right_width,
        std::max(layout.min_right_width, max_right_width));
  } else {
    right_width = 0.0f;
  }

  float center_width = total_width - left_width - right_width;
  if (layout.responsive.show_left) {
    center_width -= splitter_width;
  }
  if (layout.responsive.show_right) {
    center_width -= splitter_width;
  }
  if (center_width < min_canvas_width) {
    float deficit = min_canvas_width - center_width;
    if (layout.responsive.show_left) {
      const float shrink =
          std::min(deficit, left_width - layout.min_left_width);
      left_width -= shrink;
      deficit -= shrink;
    }
    if (deficit > 0.0f && layout.responsive.show_right) {
      const float shrink =
          std::min(deficit, right_width - layout.min_right_width);
      right_width -= shrink;
      deficit -= shrink;
    }
    center_width = std::max(
        1.0f, total_width - left_width - right_width -
                  (layout.responsive.show_left ? splitter_width : 0.0f) -
                  (layout.responsive.show_right ? splitter_width : 0.0f));
  }

  layout.left_width = left_width;
  layout.center_width = center_width;
  layout.right_width = right_width;
  return layout;
}

DungeonWorkbenchContent::DungeonWorkbenchContent(
    DungeonRoomSelector* room_selector, int* current_room_id,
    std::function<void(int)> on_room_selected,
    std::function<void(int, RoomSelectionIntent)> on_room_selected_with_intent,
    std::function<void(int)> on_save_room,
    std::function<void()> on_save_all_rooms,
    std::function<DungeonCanvasViewer*()> get_viewer,
    std::function<DungeonCanvasViewer*(int)> get_compare_viewer,
    std::function<const std::deque<int>&()> get_recent_rooms,
    std::function<void(int)> forget_recent_room,
    std::function<void(bool)> set_workflow_mode, Rom* rom)
    : room_selector_(room_selector),
      current_room_id_(current_room_id),
      on_room_selected_(std::move(on_room_selected)),
      on_room_selected_with_intent_(std::move(on_room_selected_with_intent)),
      on_save_room_(std::move(on_save_room)),
      on_save_all_rooms_(std::move(on_save_all_rooms)),
      get_viewer_(std::move(get_viewer)),
      get_compare_viewer_(std::move(get_compare_viewer)),
      get_recent_rooms_(std::move(get_recent_rooms)),
      forget_recent_room_(std::move(forget_recent_room)),
      set_workflow_mode_(std::move(set_workflow_mode)),
      rom_(rom) {
  EnsureFrameStateLoaded(BuildFrameViews(nullptr));
}

DungeonWorkbenchContent::~DungeonWorkbenchContent() = default;

void DungeonWorkbenchContent::SetUserSettings(UserSettings* settings) {
  user_settings_ = settings;
  frame_state_loaded_ = false;
  EnsureFrameStateLoaded(BuildFrameViews(nullptr));
}

std::vector<EditorViewSpec> DungeonWorkbenchContent::BuildFrameViews(
    DungeonCanvasViewer* viewer) {
  std::vector<EditorViewSpec> views;
  views.push_back({
      .id = "matrix",
      .title = "Matrix",
      .default_side = EditorFrameSide::kLeft,
      .open = true,
      .fill = true,
      .preferred_em = 16.0f,
      .min_em = 7.0f,
      .body_flags =
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
      .draw_body = [this](float) { DrawMatrixViewBody(); },
  });
  views.push_back({
      .id = "dungeons",
      .title = "Dungeons",
      .default_side = EditorFrameSide::kLeft,
      .open = true,
      .fill = false,
      .preferred_em = 14.0f,
      .min_em = 6.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = [this](float) { DrawDungeonsViewBody(); },
  });
  views.push_back({
      .id = "entrances",
      .title = "Entrances",
      .default_side = EditorFrameSide::kLeft,
      .open = false,
      .fill = false,
      .preferred_em = 13.0f,
      .min_em = 6.0f,
      .body_flags =
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
      .draw_body = [this](float) { DrawEntrancesViewBody(); },
  });
  views.push_back({
      .id = "room_props",
      .title = "Room properties",
      .default_side = EditorFrameSide::kRight,
      .open = true,
      .fill = false,
      .preferred_em = 15.0f,
      .min_em = 6.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = [this,
                    viewer](float) { DrawRoomPropertiesViewBody(viewer); },
  });
  views.push_back({
      .id = "place",
      .title = "Place",
      .default_side = EditorFrameSide::kRight,
      .open = true,
      .fill = true,
      .preferred_em = 16.0f,
      .min_em = 7.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = [this, viewer](float) { DrawPlaceViewBody(viewer); },
  });
  views.push_back({
      .id = "selected",
      .title = "Selected",
      .default_side = EditorFrameSide::kRight,
      .open = true,
      .fill = false,
      .preferred_em = 11.0f,
      .min_em = 5.0f,
      .body_flags = ImGuiWindowFlags_None,
      .draw_body = [this, viewer](float) { DrawSelectedViewBody(viewer); },
  });
  return views;
}

void DungeonWorkbenchContent::EnsureFrameStateLoaded(
    const std::vector<EditorViewSpec>& views) {
  if (frame_state_loaded_) {
    frame_state_.EnsureViewsInitialized(views);
    return;
  }
  frame_state_.left_width_em = 19.0f;
  frame_state_.right_width_em = 23.0f;
  frame_state_.show_left = layout_state_.show_left_sidebar;
  frame_state_.show_right = layout_state_.show_right_inspector;
  if (user_settings_) {
    (void)LoadEditorFrameStateFromSettings(*user_settings_, "dungeon", views,
                                           &frame_state_);
  } else {
    frame_state_.EnsureViewsInitialized(views);
  }
  layout_state_.show_left_sidebar = frame_state_.show_left;
  layout_state_.show_right_inspector = frame_state_.show_right;
  frame_state_loaded_ = true;
}

void DungeonWorkbenchContent::PersistFrameState() {
  if (!user_settings_) {
    return;
  }
  SaveEditorFrameStateToSettings(user_settings_, "dungeon", frame_state_);
  user_settings_->Save().IgnoreError();
}

void DungeonWorkbenchContent::RevealFrameView(const std::string& view_id) {
  EnsureFrameStateLoaded(BuildFrameViews(nullptr));
  auto it = frame_state_.views.find(view_id);
  if (it == frame_state_.views.end()) {
    return;
  }
  it->second.visible = true;
  it->second.open = true;
  if (it->second.side == EditorFrameSide::kLeft) {
    frame_state_.show_left = true;
    layout_state_.show_left_sidebar = true;
  } else {
    frame_state_.show_right = true;
    layout_state_.show_right_inspector = true;
  }
}

void DungeonWorkbenchContent::DrawMatrixViewBody() {
  if (!room_matrix_content_) {
    ImGui::TextDisabled(tr("Room Matrix unavailable"));
  } else if (is_standalone_tool_open_ &&
             is_standalone_tool_open_("dungeon.room_matrix")) {
    if (ImGui::Button(tr("Focus Matrix Window")) &&
        open_and_focus_standalone_tool_) {
      open_and_focus_standalone_tool_("dungeon.room_matrix");
    }
  } else {
    gui::AutoWidgetScope scope("Dungeon/Workbench/Matrix");
    const float avail_h =
        std::max(gui::ScaledPx(120.0f), ImGui::GetContentRegionAvail().y);
    room_matrix_content_->DrawInWorkbench(
        std::min(gui::ScaledPx(144.0f), avail_h * 0.25f));
  }
}

void DungeonWorkbenchContent::DrawDungeonsViewBody() {
  if (room_selector_) {
    room_selector_->DrawRoomBrowser(RoomSelectionIntent::kFocusInWorkbench);
  } else {
    ImGui::TextDisabled(tr("Room browser unavailable"));
  }
}

void DungeonWorkbenchContent::DrawEntrancesViewBody() {
  if (!entrance_navigator_content_) {
    ImGui::TextDisabled(tr("Entrance list unavailable"));
  } else if (is_standalone_tool_open_ &&
             is_standalone_tool_open_(entrance_navigator_content_->GetId())) {
    if (ImGui::Button(tr("Focus Entrance Window")) &&
        open_and_focus_standalone_tool_) {
      open_and_focus_standalone_tool_(entrance_navigator_content_->GetId());
    }
  } else {
    DrawEntranceRail();
  }
}

void DungeonWorkbenchContent::DrawEntranceRail() {
  entrance_navigator_content_->DrawGraphicsContext(
      ImGui::GetContentRegionAvail().x);
  ImGui::Separator();
  // Entrance records are global per entrance slot, so they are edited beside
  // the list that selects them rather than in the room inspector.
  // About eight rows of list, so the selected record's fields stay in view.
  const float list_height =
      std::clamp(ImGui::GetContentRegionAvail().y * 0.3f, gui::ScaledPx(120.0f),
                 ImGui::GetFrameHeightWithSpacing() * 8.0f);
  entrance_navigator_content_->DrawInWorkbench(list_height);
  DungeonCanvasViewer* viewer = get_viewer_ ? get_viewer_() : nullptr;
  ImGui::BeginDisabled(viewer && (viewer->header_read_only() ||
                                  !viewer->IsObjectInteractionEnabled()));
  if (ImGui::BeginChild("##EntranceProperties", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    entrance_navigator_content_->DrawPropertiesInWorkbench();
  }
  ImGui::EndChild();
  ImGui::EndDisabled();
}

void DungeonWorkbenchContent::DrawPlaceViewBody(DungeonCanvasViewer* viewer) {
  if (!viewer) {
    ImGui::TextDisabled(tr("No active room"));
    return;
  }

  if (inspector_mode_ == InspectorMode::Tools &&
      active_tool_ == WorkbenchTool::WallKitStudio && wall_kit_studio_panel_) {
    DrawInspectorToolPanel(*viewer);
    return;
  }

  const ImVec4 active_col = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
  const ImVec4 idle_col = ImGui::GetStyleColorVec4(ImGuiCol_Button);
  struct ModeChoice {
    const char* id;
    const char* label;
    WorkbenchTool tool;
    SidebarMode mode;
  };
  constexpr ModeChoice kChoices[] = {
      {"objects", "Objects", WorkbenchTool::ObjectSelector,
       SidebarMode::Objects},
      {"sprites", "Sprites", WorkbenchTool::SpriteEditor, SidebarMode::Sprites},
      {"doors", "Doors", WorkbenchTool::DoorEditor, SidebarMode::Doors},
      {"items", "Items", WorkbenchTool::ItemEditor, SidebarMode::Items},
  };
  const float max_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
  const bool in_tools_mode = (inspector_mode_ == InspectorMode::Tools);
  const SidebarMode effective_mode = (sidebar_mode_ == SidebarMode::Sprites ||
                                      sidebar_mode_ == SidebarMode::Doors ||
                                      sidebar_mode_ == SidebarMode::Items)
                                         ? sidebar_mode_
                                         : SidebarMode::Objects;

  for (size_t idx = 0; idx < std::size(kChoices); ++idx) {
    const auto& choice = kChoices[idx];
    const float btn_w = ImGui::CalcTextSize(choice.label).x +
                        ImGui::GetStyle().FramePadding.x * 2.0f;
    if (idx > 0 && ImGui::GetItemRectMax().x + spacing_x + btn_w <= max_right) {
      ImGui::SameLine();
    }
    const bool selected = !in_tools_mode && effective_mode == choice.mode;
    gui::StyleColorGuard guard(ImGuiCol_Button,
                               selected ? active_col : idle_col);
    if (ImGui::SmallButton(choice.label)) {
      OpenTool(choice.tool);
    }
    gui::AutoWidgetScope scope("Dungeon/Workbench/Place");
    gui::AutoRegisterLastItem("button", choice.id, choice.label);
  }

  const std::string tools_label =
      in_tools_mode ? absl::StrFormat("Tools: %s",
                                      GetWorkbenchToolShortLabel(active_tool_))
                    : std::string("Tools");
  const float tools_btn_w = ImGui::CalcTextSize(tools_label.c_str()).x +
                            ImGui::GetStyle().FramePadding.x * 2.0f;
  if (ImGui::GetItemRectMax().x + spacing_x + tools_btn_w <= max_right) {
    ImGui::SameLine();
  }
  {
    gui::StyleColorGuard guard(ImGuiCol_Button,
                               in_tools_mode ? active_col : idle_col);
    if (ImGui::SmallButton(tools_label.c_str())) {
      ImGui::OpenPopup("##PlaceToolsPickerPopup");
    }
    gui::AutoWidgetScope scope("Dungeon/Workbench/Place");
    gui::AutoRegisterLastItem("button", "tools", "Room tools");
  }
  if (ImGui::BeginPopup("##PlaceToolsPickerPopup")) {
    constexpr WorkbenchTool kTools[] = {
        WorkbenchTool::RoomGraphics,   WorkbenchTool::Palette,
        WorkbenchTool::RoomTags,       WorkbenchTool::CustomCollision,
        WorkbenchTool::WaterFill,      WorkbenchTool::MinecartTracks,
        WorkbenchTool::ObjectCoverage, WorkbenchTool::FunMetrics,
        WorkbenchTool::WallKitStudio};
    for (const auto tool : kTools) {
      const bool available = IsWorkbenchToolAvailable(tool);
      const bool selected = in_tools_mode && active_tool_ == tool;
      if (ImGui::MenuItem(GetWorkbenchToolShortLabel(tool), nullptr, selected,
                          available)) {
        OpenTool(tool);
      }
    }
    ImGui::EndPopup();
  }

  struct QuickToolChoice {
    const char* id;
    const char* icon;
    const char* label;
    WorkbenchTool tool;
  };
  constexpr QuickToolChoice kQuickTools[] = {
      {"quick_tool_wall_kit", ICON_MD_TEXTURE, "Wall-Kit & Room Studio",
       WorkbenchTool::WallKitStudio},
      {"quick_tool_palette", ICON_MD_PALETTE, "Palette Editor",
       WorkbenchTool::Palette},
      {"quick_tool_room_graphics", ICON_MD_IMAGE, "Room Graphics",
       WorkbenchTool::RoomGraphics},
      {"quick_tool_room_tags", ICON_MD_LOCAL_OFFER, "Room Tags",
       WorkbenchTool::RoomTags},
      {"quick_tool_custom_collision", ICON_MD_GRID_ON, "Custom Collision",
       WorkbenchTool::CustomCollision},
      {"quick_tool_water_fill", ICON_MD_WATER_DROP, "Water Fill",
       WorkbenchTool::WaterFill},
      {"quick_tool_minecart_tracks", ICON_MD_DIRECTIONS_RAILWAY,
       "Minecart Tracks", WorkbenchTool::MinecartTracks},
      {"quick_tool_object_coverage", ICON_MD_ANALYTICS, "Object Coverage",
       WorkbenchTool::ObjectCoverage},
      {"quick_tool_fun_metrics", ICON_MD_INSIGHTS, "Fun & Difficulty",
       WorkbenchTool::FunMetrics},
  };
  const float quick_btn_size = ImGui::GetFrameHeight();
  const float line_start_x = ImGui::GetCursorScreenPos().x;
  const float quick_max_right = line_start_x + ImGui::GetContentRegionAvail().x;
  float quick_line_x = line_start_x;
  for (size_t idx = 0; idx < std::size(kQuickTools); ++idx) {
    const auto& quick = kQuickTools[idx];
    const bool available = IsWorkbenchToolAvailable(quick.tool);
    const bool selected = in_tools_mode && active_tool_ == quick.tool;
    if (idx > 0 &&
        quick_line_x + spacing_x + quick_btn_size <= quick_max_right) {
      ImGui::SameLine();
    } else if (idx > 0) {
      quick_line_x = line_start_x;
    }
    gui::DisabledScope disabled(!available);
    gui::StyleColorGuard guard(ImGuiCol_Button,
                               selected ? active_col : idle_col);
    const std::string btn_id = absl::StrFormat("%s##%s", quick.icon, quick.id);
    if (ImGui::Button(btn_id.c_str(), ImVec2(quick_btn_size, quick_btn_size))) {
      if (selected) {
        CloseToolInspector();
      } else {
        OpenTool(quick.tool);
      }
    }
    quick_line_x = ImGui::GetItemRectMax().x;
    gui::AutoWidgetScope scope("Dungeon/Workbench/Place");
    gui::AutoRegisterLastItem("button", quick.id, quick.label);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s%s", quick.label,
                        available ? "" : " (unavailable for current project)");
    }
  }

  ImGui::Separator();

  // Quick modular workspace controls (`Pop Out` active authoring tool +
  // `Modular Windows` switch) kept compact and wrap-aware across 0.9x-1.5x.
  if (inspector_mode_ != InspectorMode::Tools) {
    const float font_size = ImGui::GetFontSize();
    const ImVec2 action_pad(std::max(gui::ScaledPx(6.0f), font_size * 0.42f),
                            std::max(gui::ScaledPx(2.0f), font_size * 0.16f));
    const float action_spacing_x =
        std::max(gui::ScaledPx(4.0f), font_size * 0.25f);
    gui::StyleVarGuard pad_guard(ImGuiStyleVar_FramePadding, action_pad);
    gui::StyleVarGuard spacing_guard(
        ImGuiStyleVar_ItemSpacing,
        ImVec2(action_spacing_x,
               std::max(gui::ScaledPx(3.0f), font_size * 0.2f)));

    const float row_start_x = ImGui::GetCursorScreenPos().x;
    const float row_max_right =
        row_start_x + std::max(ImGui::GetContentRegionAvail().x, font_size);
    const char* pop_label = ICON_MD_OPEN_IN_NEW " Pop Out";
    const char* mod_label = ICON_MD_VIEW_QUILT " Modular Windows";
    const char* compact_mod_label = ICON_MD_VIEW_QUILT " Modular";
    const float pop_w =
        ImGui::CalcTextSize(pop_label, nullptr, true).x + action_pad.x * 2.0f;
    const float full_mod_w =
        ImGui::CalcTextSize(mod_label, nullptr, true).x + action_pad.x * 2.0f;
    const bool use_compact_mod =
        (pop_w + action_spacing_x + full_mod_w) >
        std::max(ImGui::GetContentRegionAvail().x, 1.0f);
    const char* chosen_mod_label =
        use_compact_mod ? compact_mod_label : mod_label;
    const float mod_w = ImGui::CalcTextSize(chosen_mod_label, nullptr, true).x +
                        action_pad.x * 2.0f;

    const bool can_pop_out_authoring =
        IsWorkbenchToolAvailable(ResolveActivePopOutTool()) &&
        open_and_focus_standalone_tool_;
    {
      gui::DisabledScope disabled(!can_pop_out_authoring);
      if (ImGui::Button(pop_label) && can_pop_out_authoring) {
        (void)PopOutActiveTool();
      }
    }
    {
      gui::AutoWidgetScope scope("Dungeon/Workbench/Place");
      gui::AutoRegisterLastItem("button", "pop_out_authoring_tool",
                                "Pop Out Active Tool");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", tr("Pop out the active inspector tool to a standalone window"));
    }

    const float after_pop_x = ImGui::GetItemRectMax().x;
    if (after_pop_x + action_spacing_x + mod_w <= row_max_right) {
      ImGui::SameLine();
    }
    const bool can_modular = static_cast<bool>(open_modular_workspace_) ||
                             static_cast<bool>(set_workflow_mode_);
    {
      gui::DisabledScope disabled(!can_modular);
      if (ImGui::Button(chosen_mod_label) && can_modular) {
        RequestModularWorkspace();
      }
    }
    {
      gui::AutoWidgetScope scope("Dungeon/Workbench/Place");
      gui::AutoRegisterLastItem("button", "modular_windows", "Modular Windows");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s",
          tr("Switch to Modular Windows (room canvas + object selector)"));
    }
  }

  if (ImGui::BeginChild("##PlaceViewContent", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    if (inspector_mode_ == InspectorMode::Tools) {
      DrawInspectorToolPanel(*viewer);
    } else {
      const SidebarMode saved_mode = sidebar_mode_;
      sidebar_mode_ = effective_mode;
      DrawAuthoringContent(viewer);
      sidebar_mode_ = saved_mode;
    }
  }
  ImGui::EndChild();
}

void DungeonWorkbenchContent::DrawSelectedViewBody(
    DungeonCanvasViewer* viewer) {
  if (!viewer) {
    ImGui::TextDisabled(tr("No active room"));
    return;
  }
  DrawInspector(*viewer, false);
}

std::string DungeonWorkbenchContent::GetId() const {
  return "dungeon.workbench";
}
std::string DungeonWorkbenchContent::GetDisplayName() const {
  return "Dungeon Workbench";
}
std::string DungeonWorkbenchContent::GetIcon() const {
  return ICON_MD_WORKSPACES;
}
std::string DungeonWorkbenchContent::GetEditorCategory() const {
  return "Dungeon";
}
int DungeonWorkbenchContent::GetPriority() const {
  return 10;
}

void DungeonWorkbenchContent::SetRom(Rom* rom) {
  rom_ = rom;
  room_dungeon_cache_.clear();
  room_dungeon_cache_built_ = false;
  open_room_tabs_.clear();
  last_observed_room_id_ = -1;
  pending_select_tab_room_id_ = -1;
}

void DungeonWorkbenchContent::SetEmbeddedToolPanels(
    RoomTagEditorPanel* room_tags, CustomCollisionPanel* custom_collision,
    WaterFillPanel* water_fill, MinecartTrackEditorPanel* minecart_tracks,
    DungeonWallKitStudioPanel* wall_kit_studio) {
  room_tag_panel_ = room_tags;
  custom_collision_panel_ = custom_collision;
  water_fill_panel_ = water_fill;
  minecart_track_panel_ = minecart_tracks;
  wall_kit_studio_panel_ = wall_kit_studio;
}

void DungeonWorkbenchContent::SetEmbeddedEditorPanels(
    WindowContent* object_selector, WindowContent* door_editor,
    WindowContent* sprite_editor, WindowContent* item_editor,
    WindowContent* room_graphics, WindowContent* palette_editor) {
  object_selector_content_ = object_selector;
  door_editor_content_ = door_editor;
  sprite_editor_content_ = sprite_editor;
  item_editor_content_ = item_editor;
  room_graphics_content_ = room_graphics;
  palette_editor_content_ = palette_editor;
}

void DungeonWorkbenchContent::FocusRoomInspector() {
  if (narrow_dock_dead_end_) {
    narrow_overlay_pane_ = NarrowOverlayPane::kRightInspector;
  } else {
    layout_state_.show_right_inspector = true;
  }
  CloseToolInspector();
  sidebar_mode_ = SidebarMode::Room;
  right_tab_ = RightInspectorTab::Authoring;
  pending_right_tab_ = RightInspectorTab::Authoring;
  RevealFrameView("room_props");
}

void DungeonWorkbenchContent::FocusSelectionInspector() {
  if (narrow_dock_dead_end_) {
    narrow_overlay_pane_ = NarrowOverlayPane::kRightInspector;
  } else {
    layout_state_.show_right_inspector = true;
  }
  right_tab_ = RightInspectorTab::Selection;
  pending_right_tab_ = RightInspectorTab::Selection;
  RevealFrameView("selected");
}

void DungeonWorkbenchContent::FocusRoomMatrix() {
  if (narrow_dock_dead_end_) {
    narrow_overlay_pane_ = NarrowOverlayPane::kLeftBrowser;
  } else {
    layout_state_.show_left_sidebar = true;
  }
  show_room_matrix_ = true;
  explorer_tab_ = ExplorerTab::Matrix;
  pending_explorer_tab_ = ExplorerTab::Matrix;
  RevealFrameView("matrix");
}

void DungeonWorkbenchContent::FocusEntranceBrowser() {
  if (narrow_dock_dead_end_) {
    narrow_overlay_pane_ = NarrowOverlayPane::kLeftBrowser;
  } else {
    layout_state_.show_left_sidebar = true;
  }
  explorer_tab_ = ExplorerTab::Entrances;
  pending_explorer_tab_ = ExplorerTab::Entrances;
  RevealFrameView("entrances");
}

void DungeonWorkbenchContent::TriggerToolbarPaneToggleForTesting(
    bool toggle_left, bool toggle_right, float available_width) {
  const float ui_scale = gui::GetEffectiveUiScale();
  const float min_sidebar_w = std::max(
      gui::UIConfig::kContentMinWidthSidebar * ui_scale, gui::ScaledPx(260.0f));
  const float min_canvas_w =
      std::max(gui::ScaledPx(420.0f), min_sidebar_w + gui::ScaledPx(96.0f));
  const float splitter_w = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
  const bool can_fit_left =
      ResolveDungeonWorkbenchPaneLayout(
          available_width, min_canvas_w, min_sidebar_w, splitter_w,
          layout_state_.left_width, layout_state_.right_width, true, false)
          .responsive.show_left;
  const bool can_fit_right =
      ResolveDungeonWorkbenchPaneLayout(
          available_width, min_canvas_w, min_sidebar_w, splitter_w,
          layout_state_.left_width, layout_state_.right_width, false, true)
          .responsive.show_right;
  const bool can_fit_any = can_fit_left || can_fit_right;
  narrow_dock_dead_end_ = !can_fit_any;
  if (can_fit_any) {
    narrow_overlay_pane_ = NarrowOverlayPane::kNone;
    if (toggle_left) {
      layout_state_.show_left_sidebar = !layout_state_.show_left_sidebar;
    }
    if (toggle_right) {
      layout_state_.show_right_inspector = !layout_state_.show_right_inspector;
    }
    return;
  }
  if (toggle_left) {
    narrow_overlay_pane_ =
        (narrow_overlay_pane_ == NarrowOverlayPane::kLeftBrowser)
            ? NarrowOverlayPane::kNone
            : NarrowOverlayPane::kLeftBrowser;
  } else if (toggle_right) {
    narrow_overlay_pane_ =
        (narrow_overlay_pane_ == NarrowOverlayPane::kRightInspector)
            ? NarrowOverlayPane::kNone
            : NarrowOverlayPane::kRightInspector;
  }
}

void DungeonWorkbenchContent::ShowConnectedGraph() {
  layout_state_.show_connected_canvas_view = true;
  split_view_enabled_ = false;
}

void DungeonWorkbenchContent::RequestDungeonMapPopup() {
  open_dungeon_map_popup_ = true;
}

void DungeonWorkbenchContent::RequestProposalPreview() {
  show_proposal_preview_ = true;
  focus_proposal_preview_ = true;
}

bool DungeonWorkbenchContent::LoadProposalOverlay(const std::string& path) {
  std::snprintf(proposal_path_, sizeof(proposal_path_), "%s", path.c_str());
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    proposal_error_ = absl::StrFormat("Cannot open %s", path);
    return false;
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  const int max_room_id = (rom_ && rom_->is_loaded())
                              ? zelda3::ResolveRoomCount(rom_->vector()) - 1
                              : kProposalDefaultMaxRoomId;
  auto overlay = ParseDungeonProposalOverlay(buffer.str(), max_room_id);
  if (!overlay.ok()) {
    // Keep the previously loaded overlay visible; show why the new one failed.
    proposal_error_ = std::string(overlay.status().message());
    return false;
  }
  proposal_layer_visible_.clear();
  for (const auto& layer : overlay->layers) {
    proposal_layer_visible_.push_back(layer.visible ? 1 : 0);
  }
  proposal_overlay_ = std::move(*overlay);
  loaded_proposal_path_ = path;
  proposal_error_.clear();
  proposal_group_status_.clear();
  proposal_markup_.Open(std::filesystem::u8path(path));
  return true;
}

void DungeonWorkbenchContent::DrawProposalObjectGroups(
    DungeonCanvasViewer& viewer, const DungeonProposalOverlay& overlay) {
  if (overlay.object_groups.empty()) {
    return;
  }
  ImGui::TextDisabled("%s", tr("Object groups"));
  for (const auto& group : overlay.object_groups) {
    ImGui::PushID(group.id.c_str());
    const bool is_current_room =
        current_room_id_ && *current_room_id_ == group.room_id;
    ImGui::BeginDisabled(!is_current_room);
    if (ImGui::SmallButton(tr("Select in Workbench"))) {
      auto* rooms = viewer.rooms();
      const auto* room =
          rooms ? rooms->GetIfMaterialized(group.room_id) : nullptr;
      if (!room || !room->IsLoaded()) {
        proposal_group_status_ =
            tr("Open the room canvas to select this group.");
      } else {
        auto matches = ResolveProposalObjectGroup(group, group.room_id,
                                                  room->GetTileObjects());
        if (matches.ok()) {
          layout_state_.show_connected_canvas_view = false;
          split_view_enabled_ = false;
          auto& interaction = viewer.object_interaction();
          interaction.SetCurrentRoom(rooms, group.room_id);
          interaction.SetSelectedObjects(*matches);
          const auto& first = room->GetTileObjects()[matches->front()];
          viewer.ScrollToTile(first.x(), first.y());
          proposal_group_status_ =
              tr("Group selected. Drag its objects together in the Workbench.");
        } else {
          proposal_group_status_ = std::string(matches.status().message());
        }
      }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextWrapped("%s · $%02X", group.label.c_str(), group.room_id);
    ImGui::PopID();
  }
  if (!proposal_group_status_.empty()) {
    ImGui::TextWrapped("%s", proposal_group_status_.c_str());
  }
}

void DungeonWorkbenchContent::DrawProposalPreviewWindow(
    DungeonCanvasViewer& viewer) {
  if (!show_proposal_preview_) {
    return;
  }
  if (focus_proposal_preview_) {
    ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowCollapsed(false);
    focus_proposal_preview_ = false;
  }
  const ImGuiViewport* preview_viewport = ImGui::GetMainViewport();
  const ImVec2 preview_work_size =
      preview_viewport ? preview_viewport->WorkSize : ImVec2(1280.0f, 720.0f);
  const auto preview_bounds = ChromeLayoutSolver::ConstrainModalSize(
      ImVec2(1120.0f, 700.0f), ImVec2(280.0f, 240.0f), preview_work_size,
      0.95f);
  ImGui::SetNextWindowSize(preview_bounds.initial_size, ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(preview_bounds.min_size,
                                      preview_bounds.max_size);
  if (!ImGui::Begin(ICON_MD_PREVIEW " Proposal Preview##DungeonProposalPreview",
                    &show_proposal_preview_)) {
    ImGui::End();
    return;
  }

  // File row.
  util::FileDialogOptions json_options;
  json_options.filters.push_back({"Proposal Overlay", "json"});
  json_options.filters.push_back({"All Files", "*"});
  if (ImGui::Button(ICON_MD_FOLDER_OPEN " Open...")) {
    const std::string path =
        util::FileDialogWrapper::ShowOpenFileDialog(json_options);
    if (!path.empty()) {
      (void)LoadProposalOverlay(path);
    }
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(proposal_path_[0] == '\0');
  if (ImGui::Button(ICON_MD_REFRESH " Reload")) {
    (void)LoadProposalOverlay(proposal_path_);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::InputTextWithHint("##ProposalPath", tr("overlay .json path"),
                               proposal_path_, sizeof(proposal_path_),
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    (void)LoadProposalOverlay(proposal_path_);
  }
  if (!proposal_error_.empty()) {
    gui::StyleColorGuard error_color(ImGuiCol_Text,
                                     ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
    ImGui::TextWrapped("%s", proposal_error_.c_str());
  }

  if (!proposal_overlay_.has_value()) {
    ImGui::Spacing();
    ImGui::TextWrapped(
        "%s",
        tr("Open a proposal overlay (.json) to render its rooms from the "
           "loaded ROM with the proposed changes drawn on top. This window "
           "is read-only: it never edits rooms or the ROM."));
    ImGui::End();
    return;
  }
  const DungeonProposalOverlay& overlay = *proposal_overlay_;

  if (!overlay.title.empty()) {
    ImGui::TextUnformatted(overlay.title.c_str());
  }
  if (!overlay.status.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("(%s)", overlay.status.c_str());
  }
  ImGui::TextDisabled("%s", tr("Preview and markup leave the room unchanged."));

  // Layer and view controls.
  const float layer_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const auto& style = ImGui::GetStyle();
  ImGui::Checkbox(tr("Show proposal"), &proposal_show_overlay_);
  ImGui::BeginDisabled(!proposal_show_overlay_);
  for (size_t i = 0; i < overlay.layers.size(); ++i) {
    const auto& layer = overlay.layers[i];
    const float swatch_size = std::max(10.0f, ImGui::GetFontSize() * 0.9f);
    const float swatch_gap = std::max(3.0f, ImGui::GetFontSize() * 0.3f);
    const float layer_width =
        swatch_size + swatch_gap + ImGui::GetFrameHeight() +
        style.ItemInnerSpacing.x +
        ImGui::CalcTextSize(layer.label.c_str(), nullptr, true).x;
    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + layer_width <=
        layer_right) {
      ImGui::SameLine();
    }
    const uint32_t c = layer.color_rgba;
    ImGui::ColorButton(
        absl::StrFormat("##ProposalLayerSwatch%d", i).c_str(),
        ImVec4(((c >> 24) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f,
               ((c >> 8) & 0xFF) / 255.0f, 1.0f),
        ImGuiColorEditFlags_NoTooltip, ImVec2(swatch_size, swatch_size));
    ImGui::SameLine(0, swatch_gap);
    bool visible =
        i < proposal_layer_visible_.size() && proposal_layer_visible_[i] != 0;
    if (ImGui::Checkbox(
            absl::StrFormat("%s##ProposalLayer%d", layer.label, i).c_str(),
            &visible) &&
        i < proposal_layer_visible_.size()) {
      proposal_layer_visible_[i] = visible ? 1 : 0;
    }
  }
  ImGui::EndDisabled();

  ImGui::Checkbox(tr("Fit Room"), &proposal_fit_to_view_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.3f);
  ImGui::BeginDisabled(proposal_fit_to_view_);
  ImGui::SliderFloat(tr("Zoom"), &proposal_scale_, 0.25f, 2.0f, "%.2fx");
  ImGui::EndDisabled();
  if (on_room_selected_) {
    for (const auto& room : overlay.rooms) {
      ImGui::SameLine();
      if (ImGui::SmallButton(
              absl::StrFormat("Open $%02X##ProposalOpenRoom", room.room_id)
                  .c_str())) {
        on_room_selected_(room.room_id);
      }
    }
  }
  DrawProposalObjectGroups(viewer, overlay);

  // Rooms with the overlay. Reserve space for notes below.
  const float notes_height =
      overlay.notes.empty() ? 0.0f
                            : std::min(gui::ScaledPx(140.0f),
                                       ImGui::GetTextLineHeightWithSpacing() *
                                           (overlay.notes.size() + 1.5f));
  if (ImGui::BeginChild("##ProposalPreviewBody", ImVec2(0.0f, -notes_height),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    viewer.DrawProposalPreview(overlay, proposal_layer_visible_,
                               proposal_show_overlay_, proposal_scale_,
                               &proposal_markup_, proposal_fit_to_view_);
  }
  ImGui::EndChild();

  if (!overlay.notes.empty() &&
      ImGui::BeginChild("##ProposalPreviewNotes", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    for (const auto& note : overlay.notes) {
      ImGui::BulletText("%s", note.c_str());
    }
  }
  if (!overlay.notes.empty()) {
    ImGui::EndChild();
  }
  ImGui::End();
}

void DungeonWorkbenchContent::OpenObjectSelectorTool() {
  OpenTool(WorkbenchTool::ObjectSelector);
}

void DungeonWorkbenchContent::OpenDoorTool() {
  OpenTool(WorkbenchTool::DoorEditor);
}

void DungeonWorkbenchContent::OpenSpriteTool() {
  OpenTool(WorkbenchTool::SpriteEditor);
}

void DungeonWorkbenchContent::OpenItemTool() {
  OpenTool(WorkbenchTool::ItemEditor);
}

void DungeonWorkbenchContent::OpenRoomGraphicsTool() {
  OpenTool(WorkbenchTool::RoomGraphics);
}

void DungeonWorkbenchContent::OpenPaletteTool() {
  OpenTool(WorkbenchTool::Palette);
}

void DungeonWorkbenchContent::OpenRoomTagsTool() {
  OpenTool(WorkbenchTool::RoomTags);
}

void DungeonWorkbenchContent::OpenCustomCollisionTool() {
  OpenTool(WorkbenchTool::CustomCollision);
}

void DungeonWorkbenchContent::OpenWaterFillTool() {
  OpenTool(WorkbenchTool::WaterFill);
}

void DungeonWorkbenchContent::OpenMinecartTool() {
  OpenTool(WorkbenchTool::MinecartTracks);
}

void DungeonWorkbenchContent::OpenObjectCoverageTool() {
  OpenTool(WorkbenchTool::ObjectCoverage);
}

void DungeonWorkbenchContent::OpenFunMetricsTool() {
  OpenTool(WorkbenchTool::FunMetrics);
}

void DungeonWorkbenchContent::OpenWallKitStudioTool() {
  OpenTool(WorkbenchTool::WallKitStudio);
}

bool DungeonWorkbenchContent::IsToolInspectorActiveForTesting() const {
  return inspector_mode_ == InspectorMode::Tools;
}

const char* DungeonWorkbenchContent::GetInspectorModeIdForTesting() const {
  switch (inspector_mode_) {
    case InspectorMode::Inspect:
      return "inspect";
    case InspectorMode::Tools:
      return "tools";
  }
  return "unknown";
}

const char* DungeonWorkbenchContent::GetActiveToolIdForTesting() const {
  return GetWorkbenchToolId(active_tool_);
}

const char* DungeonWorkbenchContent::GetSidebarModeIdForTesting() const {
  switch (sidebar_mode_) {
    case SidebarMode::Room:
      return "room";
    case SidebarMode::Objects:
      return "objects";
    case SidebarMode::Sprites:
      return "sprites";
    case SidebarMode::Doors:
      return "doors";
    case SidebarMode::Items:
      return "items";
    case SidebarMode::Entrance:
      return "entrance";
    case SidebarMode::Tools:
      return GetWorkbenchToolId(active_tool_);
  }
  return "unknown";
}

const char* DungeonWorkbenchContent::GetExplorerTabIdForTesting() const {
  switch (explorer_tab_) {
    case ExplorerTab::Rooms:
      return "rooms";
    case ExplorerTab::Matrix:
      return "matrix";
    case ExplorerTab::Entrances:
      return "entrances";
  }
  return "unknown";
}

const char* DungeonWorkbenchContent::GetRightInspectorTabIdForTesting() const {
  switch (right_tab_) {
    case RightInspectorTab::Selection:
      return "selection";
    case RightInspectorTab::Authoring:
      return "authoring";
  }
  return "unknown";
}

void DungeonWorkbenchContent::EnsureRoomTabOpen(int room_id) {
  if (room_id < 0) {
    return;
  }
  if (std::find(open_room_tabs_.begin(), open_room_tabs_.end(), room_id) ==
      open_room_tabs_.end()) {
    open_room_tabs_.push_back(room_id);
  }
}

bool DungeonWorkbenchContent::CloseRoomTab(int room_id) {
  if (open_room_tabs_.size() <= 1) {
    return false;
  }
  auto it = std::find(open_room_tabs_.begin(), open_room_tabs_.end(), room_id);
  if (it == open_room_tabs_.end()) {
    return false;
  }
  const size_t idx =
      static_cast<size_t>(std::distance(open_room_tabs_.begin(), it));
  open_room_tabs_.erase(it);
  if (current_room_id_ && *current_room_id_ == room_id &&
      !open_room_tabs_.empty()) {
    const size_t next_idx = std::min(idx, open_room_tabs_.size() - 1);
    const int next_room_id = open_room_tabs_[next_idx];
    *current_room_id_ = next_room_id;
    last_observed_room_id_ = next_room_id;
    pending_select_tab_room_id_ = next_room_id;
    if (on_room_selected_) {
      on_room_selected_(next_room_id);
    }
  }
  return true;
}

void DungeonWorkbenchContent::CloseOtherRoomTabs(int keep_room_id) {
  if (keep_room_id < 0) {
    return;
  }
  EnsureRoomTabOpen(keep_room_id);
  open_room_tabs_ = {keep_room_id};
  last_observed_room_id_ = keep_room_id;
  pending_select_tab_room_id_ = keep_room_id;
  if (current_room_id_ && *current_room_id_ != keep_room_id) {
    *current_room_id_ = keep_room_id;
    if (on_room_selected_) {
      on_room_selected_(keep_room_id);
    }
  }
}

void DungeonWorkbenchContent::DrawSidebarPane(float width, float height,
                                              float button_size, bool compact) {
  const bool open = ImGui::BeginChild(
      "##DungeonWorkbenchSidebar", ImVec2(width, height), ImGuiChildFlags_None,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (open) {
    DrawSidebarHeader(button_size, compact);
    DrawExplorerTabBar();
    DrawExplorerTabContent();
  }
  ImGui::EndChild();
}

void DungeonWorkbenchContent::DrawSidebarHeader(float button_size,
                                                bool compact) {
  const char* label = "Explorer";
  const float action_width =
      workbench::CalcIconButtonWidth(ICON_MD_MORE_HORIZ, button_size) +
      workbench::CalcIconButtonWidth(ICON_MD_CHEVRON_LEFT, button_size) +
      ImGui::GetStyle().ItemSpacing.x;
  workbench::DrawPaneHeader(
      "##DungeonWorkbenchSidebarHeader", ICON_MD_FOLDER_OPEN, label, label,
      nullptr, compact, action_width, [&]() {
        const bool open_quick_actions = workbench::DrawHeaderIconAction(
            "SidebarQuickActions", ICON_MD_MORE_HORIZ, button_size,
            "Dungeon tools");
        {
          gui::AutoWidgetScope scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("button", "sidebar_quick_actions",
                                    "Dungeon tools");
        }
        if (open_quick_actions)
          ImGui::OpenPopup("##WorkbenchSidebarQuickActions");
        if (ImGui::BeginPopup("##WorkbenchSidebarQuickActions")) {
          if (ImGui::MenuItem("Dungeon overview"))
            ShowConnectedGraph();
          if (ImGui::MenuItem("Dungeon map"))
            RequestDungeonMapPopup();
          if (ImGui::MenuItem("Proposal Preview..."))
            RequestProposalPreview();
          if (ImGui::MenuItem("Wall-Kit & Room Studio", nullptr,
                              sidebar_mode_ == SidebarMode::Tools &&
                                  active_tool_ == WorkbenchTool::WallKitStudio))
            OpenWallKitStudioTool();
          {
            gui::AutoWidgetScope scope("Dungeon/Workbench");
            gui::AutoRegisterLastItem("menu_item", "sidebar_wall_kit_studio");
          }
          ImGui::Separator();
          const bool can_modular = static_cast<bool>(open_modular_workspace_) ||
                                   static_cast<bool>(set_workflow_mode_);
          if (ImGui::MenuItem(ICON_MD_VIEW_QUILT " Modular Windows", nullptr,
                              false, can_modular)) {
            RequestModularWorkspace();
          }
          if (ImGui::MenuItem("Keyboard Shortcuts", nullptr, false,
                              static_cast<bool>(open_keyboard_shortcuts_)))
            open_keyboard_shortcuts_();
          ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (workbench::DrawHeaderIconAction("CollapseRooms",
                                            ICON_MD_CHEVRON_LEFT, button_size,
                                            "Hide explorer")) {
          if (narrow_overlay_pane_ == NarrowOverlayPane::kLeftBrowser) {
            narrow_overlay_pane_ = NarrowOverlayPane::kNone;
          } else {
            layout_state_.show_left_sidebar = false;
          }
        }
      });
}

void DungeonWorkbenchContent::DrawExplorerTabBar() {
  if (!ImGui::BeginTabBar("##WorkbenchExplorerTabs",
                          ImGuiTabBarFlags_FittingPolicyMixed)) {
    return;
  }
  const auto draw_tab = [&](const char* label, ExplorerTab tab,
                            const char* test_id) {
    ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
    if (pending_explorer_tab_ == tab) {
      flags |= ImGuiTabItemFlags_SetSelected;
    }
    if (ImGui::BeginTabItem(label, nullptr, flags)) {
      if (pending_explorer_tab_ != tab) {
        explorer_tab_ = tab;
      }
      ImGui::EndTabItem();
    }
    {
      gui::AutoWidgetScope scope("Dungeon/Workbench");
      gui::AutoRegisterLastItem("tab_item", test_id);
    }
  };
  draw_tab("Rooms", ExplorerTab::Rooms, "explorer_rooms_tab");
  draw_tab("Matrix", ExplorerTab::Matrix, "explorer_matrix_tab");
  if (open_and_focus_standalone_tool_ &&
      ImGui::BeginPopupContextItem("##RoomMatrixHeaderMenu")) {
    if (ImGui::MenuItem(tr("Open matrix window")))
      open_and_focus_standalone_tool_("dungeon.room_matrix");
    ImGui::EndPopup();
  }
  draw_tab("Entrances", ExplorerTab::Entrances, "explorer_entrances_tab");
  pending_explorer_tab_.reset();
  ImGui::EndTabBar();
}

void DungeonWorkbenchContent::DrawExplorerTabContent() {
  ImGui::PushID("WorkbenchExplorerContent");
  switch (explorer_tab_) {
    case ExplorerTab::Rooms: {
      if (ImGui::BeginChild("##ExplorerRooms", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None)) {
        if (room_selector_) {
          room_selector_->DrawRoomBrowser(
              RoomSelectionIntent::kFocusInWorkbench);
        } else {
          ImGui::TextDisabled(tr("Room browser unavailable"));
        }
      }
      ImGui::EndChild();
      break;
    }
    case ExplorerTab::Matrix: {
      if (ImGui::BeginChild("##NavigatorMatrix", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None,
                            ImGuiWindowFlags_NoScrollbar |
                                ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!room_matrix_content_) {
          ImGui::TextDisabled("Room Matrix unavailable");
        } else if (is_standalone_tool_open_ &&
                   is_standalone_tool_open_("dungeon.room_matrix")) {
          if (ImGui::Button("Focus Matrix Window") &&
              open_and_focus_standalone_tool_) {
            open_and_focus_standalone_tool_("dungeon.room_matrix");
          }
        } else {
          gui::AutoWidgetScope scope("Dungeon/Workbench/Matrix");
          const float avail_h =
              std::max(gui::ScaledPx(120.0f), ImGui::GetContentRegionAvail().y);
          room_matrix_content_->DrawInWorkbench(
              std::min(gui::ScaledPx(144.0f), avail_h * 0.25f));
        }
      }
      ImGui::EndChild();
      break;
    }
    case ExplorerTab::Entrances: {
      if (ImGui::BeginChild("##NavigatorEntrances", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None,
                            ImGuiWindowFlags_NoScrollbar |
                                ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!entrance_navigator_content_) {
          ImGui::TextDisabled("Entrance list unavailable");
        } else if (is_standalone_tool_open_ &&
                   is_standalone_tool_open_(
                       entrance_navigator_content_->GetId())) {
          if (ImGui::Button("Focus Entrance Window") &&
              open_and_focus_standalone_tool_) {
            open_and_focus_standalone_tool_(
                entrance_navigator_content_->GetId());
          }
        } else {
          DrawEntranceRail();
        }
      }
      ImGui::EndChild();
      break;
    }
  }
  ImGui::PopID();
}

void DungeonWorkbenchContent::Draw(bool* p_open) {
  if (on_focused_ && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
    on_focused_();
  }
  (void)p_open;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  if (!rom_ || !rom_->is_loaded()) {
    ImGui::TextDisabled(ICON_MD_INFO " Load a ROM to edit dungeon rooms.");
    return;
  }
  if (room_matrix_content_ && zelda3::IsCompiledSplitTableRom(rom_->vector())) {
    room_matrix_content_->Draw(p_open);
    return;
  }
  if (!room_selector_ || !current_room_id_ || !get_viewer_) {
    ImGui::TextColored(theme.error, tr("Dungeon Workbench not wired"));
    return;
  }

  DungeonCanvasViewer* primary_viewer = get_viewer_ ? get_viewer_() : nullptr;
  DungeonCanvasViewer* compare_viewer =
      get_compare_viewer_ ? get_compare_viewer_(compare_room_id_) : nullptr;

  auto views = BuildFrameViews(primary_viewer);
  EnsureFrameStateLoaded(views);
  if (pending_reset_frame_layout_) {
    frame_state_.ResetLayout(views, 19.0f, 23.0f);
    pending_reset_frame_layout_ = false;
    PersistFrameState();
  }
  layout_state_.show_left_sidebar = frame_state_.show_left;
  layout_state_.show_right_inspector = frame_state_.show_right;

  DungeonWorkbenchLayoutState toolbar_layout = layout_state_;
  if (current_room_id_) {
    DungeonWorkbenchToolbarParams params;
    params.layout = &toolbar_layout;
    params.current_room_id = current_room_id_;
    params.previous_room_id = &previous_room_id_;
    params.split_view_enabled = &split_view_enabled_;
    params.compare_room_id = &compare_room_id_;
    params.primary_viewer = primary_viewer;
    params.compare_viewer = compare_viewer;
    params.on_room_selected = on_room_selected_;
    params.get_recent_rooms = get_recent_rooms_;
    if (on_room_selected_with_intent_) {
      params.on_open_room_panel = [this](int room_id) {
        on_room_selected_with_intent_(room_id,
                                      RoomSelectionIntent::kOpenStandalone);
      };
    }
    params.forget_recent_room = forget_recent_room_;
    params.set_workflow_mode = set_workflow_mode_;
    params.on_save_room = on_save_room_;
    params.draw_tools = [this]() {
      DrawInspectorToolPicker();
    };
    params.draw_save_content = [this]() {
      DrawApplyScopeControls(current_room_id_ ? *current_room_id_ : -1);
    };
    params.draw_layout_options = [this]() {
      DrawLayoutOptions();
    };
    params.on_request_dungeon_map = [this]() {
      RequestDungeonMapPopup();
    };
    params.compare_search_buf = compare_search_buf_;
    params.compare_search_buf_size = sizeof(compare_search_buf_);
    params.draw_entrance_context = [this](float width) {
      if (entrance_navigator_content_) {
        entrance_navigator_content_->DrawGraphicsContext(width);
      }
    };
    const bool request_panel_workflow = DungeonWorkbenchToolbar::Draw(params);
    const bool toolbar_changed_sidebars =
        (toolbar_layout.show_left_sidebar != frame_state_.show_left) ||
        (toolbar_layout.show_right_inspector != frame_state_.show_right);
    layout_state_ = toolbar_layout;
    frame_state_.show_left = layout_state_.show_left_sidebar;
    frame_state_.show_right = layout_state_.show_right_inspector;
    if (toolbar_changed_sidebars) {
      PersistFrameState();
    }
    if (request_panel_workflow &&
        (open_modular_workspace_ || set_workflow_mode_)) {
      // Defer panel visibility mutation until toolbar child/table scopes closed.
      RequestModularWorkspace();
      return;
    }
  }

  if (primary_viewer && layout_state_.show_room_context_row) {
    DrawRoomContextRow(*primary_viewer);
  }

  EditorFrameConfig frame_config;
  frame_config.editor_id = "dungeon";
  frame_config.automation_prefix = "Dungeon/Workbench";
  frame_config.show_top_bar = false;
  frame_config.default_left_width_em = 19.0f;
  frame_config.default_right_width_em = 23.0f;
  frame_config.min_sidebar_width_em = 14.0f;
  frame_config.max_sidebar_width_em = 36.0f;
  frame_config.center_flags =
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  frame_config.draw_center = [this, primary_viewer]() {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    DrawCanvasPane(std::max(1.0f, avail.x), std::max(1.0f, avail.y),
                   primary_viewer);
  };

  const float em = ImGui::GetFontSize();
  const auto space = ImGui::GetContentRegionAvail();
  const auto panes = ResolveEditorFrameSidebarWidthsPx(
      frame_config, frame_state_, space.x, em,
      ImGui::GetStyle().ItemSpacing.x * 4.0f, frame_state_.show_left,
      frame_state_.show_right);
  const bool focus_artwork =
      primary_viewer && inspector_mode_ == InspectorMode::Tools &&
      active_tool_ == WorkbenchTool::WallKitStudio && wall_kit_studio_panel_ &&
      !IsStandaloneToolOpen(active_tool_) && panes.center_px < 44.0f * em;
  if (focus_artwork) {
    // Borrow the document area while editing. Back to room restores the configured rails.
    // Keep the same ImGui document/tab IDs across a resize.
    auto artwork_frame = frame_state_;
    artwork_frame.show_left = artwork_frame.show_right = false;
    DrawEditorFrame(frame_config, views, artwork_frame);
  } else {
    const EditorFrameDrawResult frame_res =
        DrawEditorFrame(frame_config, views, frame_state_);
    layout_state_.show_left_sidebar = frame_state_.show_left;
    layout_state_.show_right_inspector = frame_state_.show_right;
    if (frame_res.layout_dirty_on_release) {
      PersistFrameState();
    }
  }

  if (primary_viewer) {
    DrawDungeonMapPopup(*primary_viewer);
    primary_viewer->DrawChestEditorPopup();
  }
}

void DungeonWorkbenchContent::DrawLayoutOptions() {
  EnsureFrameStateLoaded(BuildFrameViews(nullptr));
  gui::AutoWidgetScope automation_scope("Dungeon/WorkbenchLayout");
  const bool can_modular = static_cast<bool>(open_modular_workspace_) ||
                           static_cast<bool>(set_workflow_mode_);
  {
    gui::DisabledScope disabled(!can_modular);
    if (ImGui::Button(ICON_MD_VIEW_QUILT " Switch to Modular Windows",
                      ImVec2(-1.0f, 0.0f)) &&
        can_modular) {
      RequestModularWorkspace();
      ImGui::CloseCurrentPopup();
      return;
    }
    gui::AutoRegisterLastItem("button", "layout_modular_windows",
                              "Switch to Modular Windows");
  }
  ImGui::Separator();
  ImGui::TextUnformatted(tr("Sidebars & Views"));
  if (ImGui::Checkbox(tr("Left sidebar"), &frame_state_.show_left)) {
    layout_state_.show_left_sidebar = frame_state_.show_left;
    PersistFrameState();
  }
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("Right sidebar"), &frame_state_.show_right)) {
    layout_state_.show_right_inspector = frame_state_.show_right;
    PersistFrameState();
  }

  struct ViewToggle {
    const char* id;
    const char* label;
  };
  constexpr ViewToggle kViewToggles[] = {
      {"matrix", "Matrix"},       {"dungeons", "Dungeons"},
      {"entrances", "Entrances"}, {"room_props", "Room properties"},
      {"place", "Place"},         {"selected", "Selected"},
  };
  for (const auto& toggle : kViewToggles) {
    auto it = frame_state_.views.find(toggle.id);
    if (it == frame_state_.views.end()) {
      continue;
    }
    if (ImGui::Checkbox(tr(toggle.label), &it->second.visible)) {
      if (it->second.visible) {
        if (it->second.side == EditorFrameSide::kLeft) {
          frame_state_.show_left = true;
          layout_state_.show_left_sidebar = true;
        } else {
          frame_state_.show_right = true;
          layout_state_.show_right_inspector = true;
        }
      }
      PersistFrameState();
    }
  }

  ImGui::Separator();
  ImGui::Checkbox(tr("ZScream room property order"),
                  &use_zscream_room_props_order_);
  ImGui::Checkbox(tr("Room properties above panes"),
                  &layout_state_.show_room_context_row);
  ImGui::Checkbox(tr("Nearby rooms in spare canvas space"),
                  &layout_state_.show_nearby_rooms);

  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
  if (ImGui::SliderFloat(tr("Left width (em)"), &frame_state_.left_width_em,
                         14.0f, 36.0f, "%.1f em")) {
    PersistFrameState();
  }
  gui::AutoRegisterLastItem("slider", "Browser width");

  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
  if (ImGui::SliderFloat(tr("Right width (em)"), &frame_state_.right_width_em,
                         14.0f, 36.0f, "%.1f em")) {
    PersistFrameState();
  }
  gui::AutoRegisterLastItem("slider", "Inspector width");

  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
  ImGui::SliderFloat(tr("Nearby preview height"),
                     &layout_state_.nearby_rooms_height, gui::ScaledPx(80.0f),
                     gui::ScaledPx(180.0f), "%.0f px");
  if (ImGui::Button(tr("Reset workbench layout"))) {
    layout_state_ = {};
    navigator_tools_fraction_ = 0.30f;
    custom_left_in_compact_ = false;
    custom_right_in_compact_ = false;
    pending_reset_frame_layout_ = false;
    frame_state_.ResetLayout(BuildFrameViews(nullptr), 19.0f, 23.0f);
    PersistFrameState();
  }
  ImGui::TextDisabled(
      tr("Drag view headers or right-click to reorder and move sides."));
}

void DungeonWorkbenchContent::DrawRoomDocumentTabs(
    DungeonCanvasViewer* primary_viewer) {
  if (!current_room_id_ || *current_room_id_ < 0) {
    return;
  }
  const int current_room = *current_room_id_;
  if (current_room != last_observed_room_id_) {
    EnsureRoomTabOpen(current_room);
    pending_select_tab_room_id_ = current_room;
    last_observed_room_id_ = current_room;
  } else {
    EnsureRoomTabOpen(current_room);
  }
  if (open_room_tabs_.empty()) {
    return;
  }

  int close_tab_id = -1;
  int close_others_keep_id = -1;
  int activate_tab_id = -1;
  int cycle_delta = 0;
  const bool can_close = open_room_tabs_.size() > 1;
  const project::YazeProject* project =
      primary_viewer ? primary_viewer->project() : nullptr;
  auto* rooms = primary_viewer ? primary_viewer->rooms() : nullptr;

  const auto current_it =
      std::find(open_room_tabs_.begin(), open_room_tabs_.end(), current_room);
  const int current_idx =
      current_it != open_room_tabs_.end()
          ? static_cast<int>(std::distance(open_room_tabs_.begin(), current_it))
          : -1;
  const bool can_prev = current_idx > 0;
  const bool can_next =
      current_idx >= 0 &&
      current_idx + 1 < static_cast<int>(open_room_tabs_.size());

  const float nav_btn_size = ImGui::GetFrameHeight();
  const float nav_gap = ImGui::GetStyle().ItemInnerSpacing.x;
  const float nav_strip_w = nav_btn_size * 2.0f + nav_gap;
  bool drew_tab_bar = false;
  ImVec2 tab_strip_min(0.0f, 0.0f);
  ImVec2 tab_strip_max(0.0f, 0.0f);

  if (ImGui::BeginTable(
          "##WorkbenchRoomTabsStrip", 2,
          ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoBordersInBody)) {
    ImGui::TableSetupColumn("Tabs", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Nav", ImGuiTableColumnFlags_WidthFixed,
                            nav_strip_w);
    ImGui::TableNextColumn();
    tab_strip_min = ImGui::GetCursorScreenPos();
    tab_strip_max = ImVec2(tab_strip_min.x + ImGui::GetContentRegionAvail().x,
                           tab_strip_min.y + nav_btn_size);

    constexpr ImGuiTabBarFlags kTabBarFlags =
        ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll |
        ImGuiTabBarFlags_TabListPopupButton;
    if (ImGui::BeginTabBar("##WorkbenchRoomDocumentTabs", kTabBarFlags)) {
      drew_tab_bar = true;
      for (const int tab_room_id : open_room_tabs_) {
        const std::string room_label =
            dungeon_project_labels::GetRoomLabel(project, tab_room_id);
        std::string short_label = room_label;
        if (short_label.size() > 22) {
          short_label.resize(19);
          short_label += "...";
        }
        const std::string tab_text =
            absl::StrFormat("[%03X] %s###WorkbenchRoomTab_%d", tab_room_id,
                            short_label, tab_room_id);

        ImGuiTabItemFlags item_flags = ImGuiTabItemFlags_None;
        if (pending_select_tab_room_id_ == tab_room_id) {
          item_flags |= ImGuiTabItemFlags_SetSelected;
        }
        bool dirty = false;
        if (rooms) {
          if (const auto* room = rooms->GetIfMaterialized(tab_room_id)) {
            dirty = room->HasUnsavedChanges();
          }
        }
        if (dirty) {
          item_flags |= ImGuiTabItemFlags_UnsavedDocument;
        }

        bool tab_open = true;
        const bool selected = ImGui::BeginTabItem(
            tab_text.c_str(), can_close ? &tab_open : nullptr, item_flags);
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("[%03X] %s%s", tab_room_id, room_label.c_str(),
                            dirty ? " (Unsaved)" : "");
        }
        if (can_close && ImGui::IsItemHovered() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
          close_tab_id = tab_room_id;
        }
        if (ImGui::BeginPopupContextItem(
                absl::StrFormat("##RoomTabCtx_%d", tab_room_id).c_str())) {
          if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Pop Out Room to Window")) {
            if (on_pop_out_room_) {
              on_pop_out_room_(tab_room_id);
            } else if (on_room_selected_with_intent_) {
              on_room_selected_with_intent_(
                  tab_room_id, RoomSelectionIntent::kOpenStandalone);
            }
          }
          if (ImGui::MenuItem(ICON_MD_FILTER_NONE " Duplicate Room View")) {
            if (on_duplicate_room_view_) {
              on_duplicate_room_view_(tab_room_id);
            } else if (on_room_selected_with_intent_) {
              on_room_selected_with_intent_(
                  tab_room_id, RoomSelectionIntent::kOpenStandalone);
            }
          }
          if (ImGui::MenuItem(ICON_MD_COMPARE_ARROWS " Compare Side-by-Side")) {
            if (tab_room_id != current_room) {
              compare_room_id_ = tab_room_id;
              split_view_enabled_ = true;
              layout_state_.show_connected_canvas_view = false;
            } else {
              if (compare_room_id_ < 0 || compare_room_id_ == current_room) {
                if (get_recent_rooms_) {
                  for (int recent : get_recent_rooms_()) {
                    if (recent != current_room) {
                      compare_room_id_ = recent;
                      break;
                    }
                  }
                }
              }
              if (compare_room_id_ >= 0 && compare_room_id_ != current_room) {
                split_view_enabled_ = !split_view_enabled_;
                layout_state_.show_connected_canvas_view = false;
              }
            }
          }
          if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Room ID / Name")) {
            const std::string text =
                absl::StrFormat("0x%03X %s", tab_room_id, room_label);
            ImGui::SetClipboardText(text.c_str());
          }
          ImGui::Separator();
          if (ImGui::MenuItem(ICON_MD_CLOSE " Close", nullptr, false,
                              can_close)) {
            close_tab_id = tab_room_id;
          }
          if (ImGui::MenuItem("Close Others", nullptr, false, can_close)) {
            close_others_keep_id = tab_room_id;
          }
          ImGui::EndPopup();
        }
        if (selected) {
          if (pending_select_tab_room_id_ != tab_room_id &&
              tab_room_id != current_room && tab_open) {
            activate_tab_id = tab_room_id;
          }
          ImGui::EndTabItem();
        }
        if (!tab_open && can_close) {
          close_tab_id = tab_room_id;
        }
      }
      pending_select_tab_room_id_ = -1;
      ImGui::EndTabBar();
    }

    ImGui::TableNextColumn();
    {
      gui::DisabledScope disable_prev(!can_prev);
      if (gui::SmallIconButton(ICON_MD_CHEVRON_LEFT "##RoomTabPrev",
                               nav_btn_size)) {
        cycle_delta = -1;
      }
      gui::AutoWidgetScope scope("Dungeon/Workbench/Tabs");
      gui::AutoRegisterLastItem("button", "room_tab_prev", "Previous room tab");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(tr("Previous open room tab"));
      }
    }
    ImGui::SameLine(0.0f, nav_gap);
    {
      gui::DisabledScope disable_next(!can_next);
      if (gui::SmallIconButton(ICON_MD_CHEVRON_RIGHT "##RoomTabNext",
                               nav_btn_size)) {
        cycle_delta = 1;
      }
      gui::AutoWidgetScope scope("Dungeon/Workbench/Tabs");
      gui::AutoRegisterLastItem("button", "room_tab_next", "Next room tab");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(tr("Next open room tab"));
      }
    }
    ImGui::EndTable();
  }

  // Allow mouse-wheel scrolling over the room tab bar to step between open tabs.
  if (drew_tab_bar && open_room_tabs_.size() > 1 &&
      !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool pointer_on_tabs =
        ImGui::IsMouseHoveringRect(tab_strip_min, tab_strip_max, false);
    const float wheel = io.MouseWheel != 0.0f ? -io.MouseWheel : io.MouseWheelH;
    if (pointer_on_tabs && std::abs(wheel) > 0.01f) {
      cycle_delta = (wheel > 0.0f) ? 1 : -1;
    }
  }

  if (cycle_delta != 0 && current_idx >= 0) {
    const int next_idx =
        std::clamp(current_idx + cycle_delta, 0,
                   static_cast<int>(open_room_tabs_.size()) - 1);
    if (next_idx != current_idx) {
      activate_tab_id = open_room_tabs_[static_cast<size_t>(next_idx)];
      pending_select_tab_room_id_ = activate_tab_id;
    }
  }

  if (close_others_keep_id >= 0) {
    CloseOtherRoomTabs(close_others_keep_id);
  } else if (close_tab_id >= 0) {
    CloseRoomTab(close_tab_id);
  } else if (activate_tab_id >= 0 && activate_tab_id != current_room) {
    *current_room_id_ = activate_tab_id;
    last_observed_room_id_ = activate_tab_id;
    if (on_room_selected_) {
      on_room_selected_(activate_tab_id);
    }
  }
}

void DungeonWorkbenchContent::DrawCanvasPane(
    float width, float height, DungeonCanvasViewer* primary_viewer) {
  const bool canvas_open = ImGui::BeginChild(
      "##DungeonWorkbenchCanvas", ImVec2(width, height), ImGuiChildFlags_None,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (canvas_open) {
    DrawRoomDocumentTabs(primary_viewer);
    if (primary_viewer && inspector_mode_ == InspectorMode::Tools &&
        active_tool_ == WorkbenchTool::WallKitStudio &&
        wall_kit_studio_panel_ && !IsStandaloneToolOpen(active_tool_)) {
      if (ImGui::Button(ICON_MD_ARROW_BACK " Back to room"))
        CloseToolInspector();
      if (open_and_focus_standalone_tool_) {
        ImGui::SameLine();
        if (ImGui::Button(ICON_MD_OPEN_IN_NEW " Open in window"))
          PopOutActiveTool();
      }
      ImGui::Separator();
      if (ImGui::BeginChild("##RoomArtwork", ImVec2(0, 0)))
        DrawWorkbenchTool(*primary_viewer, WorkbenchTool::WallKitStudio);
      ImGui::EndChild();
      ImGui::EndChild();
      return;
    }
    if (primary_viewer) {
      // Reserve a fixed strip at the bottom for the status bar so neither
      // single-room, split, nor connected-mode rendering can run past it and
      // clip against the outer window chrome. Inner scrolling (wheel zoom in
      // connected mode, canvas pan in single-room) happens inside this body
      // child — the outer ##DungeonWorkbenchCanvas never needs a scrollbar.
      const float status_bar_reserved =
          std::max(
              ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f,
              gui::UIConfig::kStatusBarHeight) +
          ImGui::GetStyle().ItemSpacing.y;

      const bool connected_mode = layout_state_.show_connected_canvas_view;
      const ImVec2 body_available = ImGui::GetContentRegionAvail();
      const float nearby_height =
          layout_state_.show_nearby_rooms && !connected_mode &&
                  !split_view_enabled_
              ? ResolveDungeonWorkbenchNearbyHeight(
                    body_available.x - ImGui::GetStyle().WindowPadding.x * 2,
                    body_available.y - status_bar_reserved -
                        ImGui::GetStyle().WindowPadding.y * 2,
                    layout_state_.nearby_rooms_height,
                    ImGui::GetStyle().ItemSpacing.y)
              : 0.0f;
      const float nearby_reserved =
          nearby_height > 0.0f ? nearby_height + ImGui::GetStyle().ItemSpacing.y
                               : 0.0f;
      ImGuiWindowFlags body_flags =
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
      if (connected_mode) {
        // Body child owns the connected-mode scroll container; matrix no
        // longer nests its own BeginChild for scrolling.
        const ImVec2 content_size =
            primary_viewer->GetConnectedContentSize(*current_room_id_);
        const float scale = primary_viewer->ConnectedCanvasScale();
        ImGui::SetNextWindowContentSize(
            ImVec2(content_size.x * scale, content_size.y * scale));
        body_flags = ImGuiWindowFlags_HorizontalScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse;
      }
      const bool body_open = ImGui::BeginChild(
          "##DungeonCanvasBody",
          ImVec2(0.0f, -status_bar_reserved - nearby_reserved),
          ImGuiChildFlags_None, body_flags);
      if (body_open) {
        if (connected_mode) {
          split_view_enabled_ = false;
          if (primary_viewer->DrawConnectedRoomMatrix(*current_room_id_)
                  .has_value()) {
            layout_state_.show_connected_canvas_view = false;
          }
        } else if (split_view_enabled_) {
          DrawSplitView(*primary_viewer);
        } else {
          primary_viewer->DrawDungeonCanvas(*current_room_id_);
        }
        if (on_primary_canvas_drawn_) {
          on_primary_canvas_drawn_(*primary_viewer);
        }
      }
      ImGui::EndChild();

      if (nearby_height > 0.0f) {
        const float preview_y = ImGui::GetCursorPosY();
        primary_viewer->DrawNearbyRoomPreviews(*current_room_id_,
                                               nearby_height);
        if (ImGui::GetCursorPosY() == preview_y) {
          ImGui::Dummy(ImVec2(0.0f, nearby_height));
        }
      }

      const char* tool_mode =
          primary_viewer->object_interaction().mode_manager().GetModeName();
      bool room_dirty = false;
      if (auto* rooms = primary_viewer->rooms();
          rooms && current_room_id_ && *current_room_id_ >= 0) {
        if (const auto* room = rooms->GetIfMaterialized(*current_room_id_)) {
          room_dirty = room->HasUnsavedChanges();
        }
      }
      auto status =
          DungeonStatusBar::BuildState(*primary_viewer, tool_mode, room_dirty);
      status.workflow_mode = layout_state_.show_connected_canvas_view
                                 ? workflow_mode_names::kConnected
                                 : nullptr;
      status.workflow_primary = true;
      if (can_undo_)
        status.can_undo = can_undo_();
      if (can_redo_)
        status.can_redo = can_redo_();
      if (undo_desc_) {
        static std::string s_undo_desc;
        s_undo_desc = undo_desc_();
        status.undo_desc = s_undo_desc.empty() ? nullptr : s_undo_desc.c_str();
      }
      if (redo_desc_) {
        static std::string s_redo_desc;
        s_redo_desc = redo_desc_();
        status.redo_desc = s_redo_desc.empty() ? nullptr : s_redo_desc.c_str();
      }
      if (undo_depth_)
        status.undo_depth = undo_depth_();
      status.on_undo = on_undo_;
      status.on_redo = on_redo_;
      if (!layout_state_.show_connected_canvas_view) {
        status.on_selection = [this]() {
          FocusSelectionInspector();
        };
      }
      DungeonStatusBar::Draw(status);
    } else {
      ImGui::TextDisabled(tr("No active viewer"));
    }
  }
  ImGui::EndChild();
  // Floating, independent window; drawn here so it stays available while the
  // navigation sidebar is collapsed.
  if (primary_viewer) {
    DrawProposalPreviewWindow(*primary_viewer);
  }
}

void DungeonWorkbenchContent::DrawInspectorPane(float width, float height,
                                                float button_size, bool compact,
                                                DungeonCanvasViewer* viewer) {
  const bool open = ImGui::BeginChild(
      "##DungeonWorkbenchInspector", ImVec2(width, height),
      ImGuiChildFlags_Borders,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (open) {
    DrawInspectorHeader(button_size, compact);
    DrawRightInspectorTabBar();
    if (right_tab_ == RightInspectorTab::Selection) {
      if (ImGui::BeginChild("##WorkbenchSelection", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None)) {
        if (viewer) {
          DrawInspector(*viewer, compact);
        } else {
          ImGui::TextDisabled("No active room");
        }
      }
      ImGui::EndChild();
    } else {
      const float rail_width = ImGui::GetFrameHeight() + gui::ScaledPx(8.0f);
      if (ImGui::BeginChild("##WorkbenchRail", ImVec2(rail_width, 0.0f),
                            ImGuiChildFlags_None)) {
        DrawAuthoringRail();
      }
      ImGui::EndChild();
      ImGui::SameLine();
      if (ImGui::BeginChild("##NavigatorTools", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None)) {
        DrawAuthoringContent(viewer);
      }
      ImGui::EndChild();
    }
  }
  ImGui::EndChild();
}

void DungeonWorkbenchContent::DrawRightInspectorTabBar() {
  if (!ImGui::BeginTabBar("##WorkbenchRightTabs",
                          ImGuiTabBarFlags_FittingPolicyMixed)) {
    return;
  }
  const auto draw_tab = [&](const char* label, RightInspectorTab tab,
                            const char* test_id) {
    ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
    if (pending_right_tab_ == tab) {
      flags |= ImGuiTabItemFlags_SetSelected;
    }
    if (ImGui::BeginTabItem(label, nullptr, flags)) {
      if (pending_right_tab_ != tab) {
        right_tab_ = tab;
      }
      ImGui::EndTabItem();
    }
    {
      gui::AutoWidgetScope scope("Dungeon/Workbench");
      gui::AutoRegisterLastItem("tab_item", test_id);
    }
  };
  draw_tab("Selection", RightInspectorTab::Selection, "right_selection_tab");
  draw_tab("Authoring", RightInspectorTab::Authoring, "right_authoring_tab");
  pending_right_tab_.reset();
  ImGui::EndTabBar();
}

void DungeonWorkbenchContent::DrawAuthoringRail() {
  gui::AutoWidgetScope scope("Dungeon/WorkbenchRail");
  const float size = ImGui::GetFrameHeight() + gui::ScaledPx(4.0f);
  const auto draw = [&](const char* id, const char* icon, const char* label,
                        bool selected, auto action) {
    gui::StyleColorGuard color(
        ImGuiCol_Button,
        ImGui::GetStyleColorVec4(selected ? ImGuiCol_ButtonActive
                                          : ImGuiCol_Button));
    ImGui::PushID(id);
    ImGui::SetCursorPosX(
        ImGui::GetCursorPosX() +
        std::max(0.0f, (ImGui::GetContentRegionAvail().x - size) * 0.5f));
    if (gui::CenteredIconButton(icon, size))
      action();
    gui::AutoRegisterLastItem("button", id, label);
    if (selected) {
      const ImVec2 p = ImGui::GetItemRectMin();
      ImGui::GetWindowDrawList()->AddLine(
          p, ImVec2(p.x, p.y + size), ImGui::GetColorU32(ImGuiCol_CheckMark),
          2.0f);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", label);
    ImGui::PopID();
  };
  struct Choice {
    const char* id;
    const char* icon;
    const char* label;
    WorkbenchTool tool;
    SidebarMode mode;
  };
  constexpr Choice choices[] = {
      {"objects", ICON_MD_WIDGETS, "Objects", WorkbenchTool::ObjectSelector,
       SidebarMode::Objects},
      {"sprites", ICON_MD_PEST_CONTROL, "Sprites", WorkbenchTool::SpriteEditor,
       SidebarMode::Sprites},
      {"doors", ICON_MD_DOOR_FRONT, "Doors", WorkbenchTool::DoorEditor,
       SidebarMode::Doors},
      {"items", ICON_MD_INVENTORY_2, "Items", WorkbenchTool::ItemEditor,
       SidebarMode::Items},
  };
  for (const auto& choice : choices)
    draw(choice.id, choice.icon, choice.label, sidebar_mode_ == choice.mode,
         [this, &choice]() { OpenTool(choice.tool); });
  draw("room", ICON_MD_TUNE, "Room Props", sidebar_mode_ == SidebarMode::Room,
       [this]() { FocusRoomInspector(); });
  ImGui::Separator();
  constexpr Choice tools[] = {
      {"wall_kit", ICON_MD_AUTO_FIX_HIGH, "Walls", WorkbenchTool::WallKitStudio,
       SidebarMode::Tools},
      {"palette", ICON_MD_PALETTE, "Palette", WorkbenchTool::Palette,
       SidebarMode::Tools},
      {"minecart", ICON_MD_TRAIN, "Tracks", WorkbenchTool::MinecartTracks,
       SidebarMode::Tools},
      {"custom_collision", ICON_MD_GRID_ON, "Collision",
       WorkbenchTool::CustomCollision, SidebarMode::Tools},
  };
  for (const auto& choice : tools)
    draw(choice.id, choice.icon, choice.label,
         sidebar_mode_ == SidebarMode::Tools && active_tool_ == choice.tool,
         [this, &choice]() { OpenTool(choice.tool); });
}

void DungeonWorkbenchContent::DrawAuthoringContent(
    DungeonCanvasViewer* viewer) {
  if (!viewer) {
    ImGui::TextDisabled("No active room");
    return;
  }
  ImGui::PushID("WorkbenchSidebarMode");
  if (sidebar_mode_ == SidebarMode::Room) {
    DrawInspectorShelfRoom(*viewer);
  } else if (sidebar_mode_ == SidebarMode::Tools) {
    DrawInspectorToolPanel(*viewer);
  } else {
    WindowContent* content = nullptr;
    switch (sidebar_mode_) {
      case SidebarMode::Objects:
        content = object_selector_content_;
        break;
      case SidebarMode::Sprites:
        content = sprite_editor_content_;
        break;
      case SidebarMode::Doors:
        content = door_editor_content_;
        break;
      case SidebarMode::Items:
        content = item_editor_content_;
        break;
      default:
        break;
    }
    if (!content) {
      ImGui::TextDisabled("Authoring tool unavailable");
    } else if (is_standalone_tool_open_ &&
               is_standalone_tool_open_(content->GetId())) {
      if (ImGui::Button("Focus Window") && open_and_focus_standalone_tool_)
        open_and_focus_standalone_tool_(content->GetId());
    } else if (auto* selector = dynamic_cast<ObjectSelectorContent*>(content)) {
      selector->DrawInWorkbench();
    } else if (auto* sprites = dynamic_cast<SpriteEditorPanel*>(content)) {
      sprites->DrawInWorkbench();
    } else if (auto* doors = dynamic_cast<DoorEditorContent*>(content)) {
      doors->DrawInWorkbench();
    } else if (auto* items = dynamic_cast<ItemEditorPanel*>(content)) {
      items->DrawInWorkbench();
    } else {
      content->Draw(nullptr);
    }
  }
  ImGui::PopID();
}

void DungeonWorkbenchContent::DrawInspectorHeader(float button_size,
                                                  bool compact) {
  const bool can_pop_out = CanPopOutActiveTool();
  const bool can_modular = static_cast<bool>(open_modular_workspace_) ||
                           static_cast<bool>(set_workflow_mode_);
  const float spacing_x =
      std::max(ImGui::GetStyle().ItemSpacing.x, gui::ScaledPx(4.0f));
  float action_width =
      workbench::CalcIconButtonWidth(ICON_MD_CHEVRON_RIGHT, button_size);
  if (can_pop_out) {
    action_width +=
        workbench::CalcIconButtonWidth(ICON_MD_OPEN_IN_NEW, button_size) +
        spacing_x;
  }
  if (can_modular) {
    action_width +=
        workbench::CalcIconButtonWidth(ICON_MD_VIEW_QUILT, button_size) +
        spacing_x;
  }

  workbench::DrawPaneHeader(
      "##DungeonWorkbenchInspectorHeader", ICON_MD_TUNE, "Inspector",
      "Inspector", nullptr, compact, action_width, [&]() {
        bool drew_prev = false;
        if (can_pop_out) {
          if (workbench::DrawHeaderIconAction(
                  "InspectorPopOutTool", ICON_MD_OPEN_IN_NEW, button_size,
                  "Pop out active inspector tool")) {
            (void)PopOutActiveTool();
          }
          gui::AutoWidgetScope scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("button", "inspector_pop_out_tool",
                                    "Pop Out Tool");
          drew_prev = true;
        }
        if (can_modular) {
          if (drew_prev) {
            ImGui::SameLine();
          }
          if (workbench::DrawHeaderIconAction("InspectorModularWindows",
                                              ICON_MD_VIEW_QUILT, button_size,
                                              "Switch to Modular Windows")) {
            RequestModularWorkspace();
          }
          gui::AutoWidgetScope scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("button", "inspector_modular_windows",
                                    "Modular Windows");
          drew_prev = true;
        }
        if (drew_prev) {
          ImGui::SameLine();
        }
        if (workbench::DrawHeaderIconAction("CollapseInspector",
                                            ICON_MD_CHEVRON_RIGHT, button_size,
                                            "Hide inspector")) {
          if (narrow_overlay_pane_ == NarrowOverlayPane::kRightInspector) {
            narrow_overlay_pane_ = NarrowOverlayPane::kNone;
          } else {
            layout_state_.show_right_inspector = false;
          }
        }
      });
}

void DungeonWorkbenchContent::DrawSplitView(
    DungeonCanvasViewer& primary_viewer) {
  if (!current_room_id_ || !split_view_enabled_ || compare_room_id_ < 0) {
    if (split_view_enabled_) {
      split_view_enabled_ = false;
    }
    return;
  }

  // Choose a sensible default compare room (most-recent non-current).
  if (compare_room_id_ < 0 || compare_room_id_ == *current_room_id_) {
    if (get_recent_rooms_) {
      for (int rid : get_recent_rooms_()) {
        if (rid != *current_room_id_) {
          compare_room_id_ = rid;
          break;
        }
      }
    }
  }

  if (compare_room_id_ < 0) {
    // Nothing to compare yet.
    split_view_enabled_ = false;
    primary_viewer.DrawDungeonCanvas(*current_room_id_);
    return;
  }

  constexpr ImGuiTableFlags kSplitFlags =
      ImGuiTableFlags_Resizable | ImGuiTableFlags_NoPadOuterX |
      ImGuiTableFlags_NoPadInnerX | ImGuiTableFlags_BordersInnerV;

  if (!ImGui::BeginTable("##DungeonWorkbenchSplit", 2, kSplitFlags)) {
    primary_viewer.DrawDungeonCanvas(*current_room_id_);
    return;
  }

  ImGui::TableSetupColumn("Active", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("Compare", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableNextRow();

  DungeonCanvasViewer* compare_viewer =
      get_compare_viewer_ ? get_compare_viewer_(compare_room_id_) : nullptr;

  // Active pane (minimum height so canvas never collapses)
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  const project::YazeProject* active_project = primary_viewer.project();
  ImGui::TextDisabled(
      ICON_MD_CROP_FREE " Active  [%03X] %s", *current_room_id_,
      dungeon_project_labels::GetRoomLabel(active_project, *current_room_id_)
          .c_str());
  ImGui::Separator();
  const bool split_active_open = gui::LayoutHelpers::BeginContentChild(
      "##SplitActive", ImVec2(1.0f, 1.0f), false,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (split_active_open) {
    primary_viewer.DrawDungeonCanvas(*current_room_id_);
  }
  gui::LayoutHelpers::EndContentChild();

  // Compare pane
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  const project::YazeProject* compare_project =
      compare_viewer ? compare_viewer->project() : active_project;
  ImGui::TextDisabled(
      ICON_MD_COMPARE_ARROWS " Compare [%03X] %s", compare_room_id_,
      dungeon_project_labels::GetRoomLabel(compare_project, compare_room_id_)
          .c_str());
  ImGui::Separator();
  const bool split_compare_open = gui::LayoutHelpers::BeginContentChild(
      "##SplitCompare", ImVec2(1.0f, 1.0f), false,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (split_compare_open) {
    if (compare_viewer) {
      if (layout_state_.sync_split_view) {
        compare_viewer->canvas().ApplyScaleSnapshot(
            primary_viewer.canvas().GetConfig());
      }
      compare_viewer->DrawDungeonCanvas(compare_room_id_);
    } else {
      ImGui::TextDisabled(tr("No compare viewer"));
    }
  }
  gui::LayoutHelpers::EndContentChild();

  ImGui::EndTable();
}

void DungeonWorkbenchContent::BuildRoomDungeonCache() {
  room_dungeon_cache_.clear();
  room_dungeon_cache_built_ = true;  // Always set, even if ROM missing.
  if (!rom_ || !rom_->is_loaded() ||
      !zelda3::ResolveEntranceLayout(rom_->vector()).ok())
    return;

  // Short dungeon names for display in the inspector badge.
  // Indices 0-13 = vanilla ALTTP dungeons; higher indices = custom/Oracle.
  static const char* const kShortNames[] = {
      "Sewers", "HC",    "Eastern", "Desert", "A-Tower", "Swamp",  "PoD",
      "Misery", "Skull", "Ice",     "Hera",   "Thieves", "Turtle", "GT",
  };
  constexpr int kVanillaCount =
      static_cast<int>(sizeof(kShortNames) / sizeof(kShortNames[0]));

  const int room_count = (rom_ && rom_->is_loaded())
                             ? zelda3::ResolveRoomCount(rom_->vector())
                             : zelda3::kNumberOfRooms;
  auto AddRoom = [&](int room_id, int dungeon_id) {
    if (room_id < 0 || room_id >= room_count)
      return;
    if (room_dungeon_cache_.contains(room_id))
      return;  // Entrance wins over spawn.
    if (dungeon_id >= 0 && dungeon_id < kVanillaCount) {
      room_dungeon_cache_[room_id] = kShortNames[dungeon_id];
    } else {
      char buf[16];
      snprintf(buf, sizeof(buf), "Dungeon %02X", dungeon_id);
      room_dungeon_cache_[room_id] = buf;
    }
  };

  // Standard entrances — authoritative dungeon assignment.
  int active_entrances = zelda3::kNumRegularDungeonEntrances;
  if (rom_ && rom_->is_loaded()) {
    if (auto layout = zelda3::ResolveEntranceLayout(rom_->vector());
        layout.ok()) {
      active_entrances = zelda3::ActiveRegularEntranceCount(*layout);
    }
  }
  for (int i = 0; i < active_entrances; ++i) {
    zelda3::RoomEntrance ent(rom_, static_cast<uint8_t>(i), false);
    if (!ent.load_status().ok() || ent.room_ < 0 || ent.room_ >= room_count)
      continue;
    int did = ent.dungeon_id_;
    if (did >= 0 && did < kVanillaCount) {
      room_dungeon_cache_[ent.room_] = kShortNames[did];
    } else {
      char buf[16];
      snprintf(buf, sizeof(buf), "Dungeon %02X", did);
      room_dungeon_cache_[ent.room_] = buf;
    }
  }

  // Spawn points — fill in rooms not covered by entrances.
  for (int i = 0; i < zelda3::kNumDungeonSpawnPoints; ++i) {
    zelda3::RoomEntrance ent(rom_, static_cast<uint8_t>(i), true);
    if (ent.load_status().ok())
      AddRoom(static_cast<int>(ent.room_), static_cast<int>(ent.dungeon_id_));
  }
}

void DungeonWorkbenchContent::DrawInspector(DungeonCanvasViewer& viewer,
                                            bool compact) {
  // Gentle compaction only; inspector sections own their own internal
  // spacing (collapsing-header headers, action buttons), so let the theme
  // defaults shape inter-section breathing room here.
  gui::StyleVarGuard item_spacing_guard(
      ImGuiStyleVar_ItemSpacing,
      ImVec2(std::max(ImGui::GetStyle().ItemSpacing.x, 4.0f),
             std::max(4.0f, ImGui::GetStyle().ItemSpacing.y - 1.0f)));
  DrawInspectorShelf(viewer, compact);
}

void DungeonWorkbenchContent::SetAllSaveFlags(bool value) {
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSaveObjects = value;
  flags.kSaveSprites = value;
  flags.kSaveRoomHeaders = value;
  flags.kSaveChests = value;
  flags.kSavePotItems = value;
  flags.kSaveEntrances = value;
  flags.kSavePalettes = value;
  flags.kSaveCollision = value;
  flags.kSaveBlocks = value;
  flags.kSaveTorches = value;
  flags.kSavePits = value;
}

void DungeonWorkbenchContent::DrawApplyScopeControls(int room_id) {
  auto& flags = core::FeatureFlags::get().dungeon;
  ImGui::TextUnformatted(tr("Room content to apply"));
  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX;
  if (ImGui::BeginTable("##WorkbenchSaveContentFlags", 2, kFlags,
                        ImVec2(ImGui::GetFontSize() * 24.5f, 0.0f))) {
    auto draw_checkbox = [](const char* label, bool* value) {
      ImGui::TableNextColumn();
      ImGui::Checkbox(label, value);
    };
    ImGui::TableNextRow();
    draw_checkbox("Room objects", &flags.kSaveObjects);
    draw_checkbox("Room sprites", &flags.kSaveSprites);
    ImGui::TableNextRow();
    draw_checkbox("Room properties", &flags.kSaveRoomHeaders);
    draw_checkbox("Chest contents", &flags.kSaveChests);
    ImGui::TableNextRow();
    draw_checkbox("Items under pots", &flags.kSavePotItems);
    draw_checkbox("Palettes", &flags.kSavePalettes);
    ImGui::TableNextRow();
    draw_checkbox("Custom collision", &flags.kSaveCollision);
    ImGui::TableNextColumn();
    ImGui::BeginDisabled();
    ImGui::Checkbox("Water Fill", &flags.kSaveWaterFillZones);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "Water Fill saving is fixed when the project opens. Change "
          "save_dungeon_water_fill_zones in the .yaze file, then reopen the "
          "project.");
    }
    ImGui::TableNextRow();
    draw_checkbox("Push blocks", &flags.kSaveBlocks);
    draw_checkbox("Torches", &flags.kSaveTorches);
    ImGui::TableNextRow();
    draw_checkbox("Pit damage", &flags.kSavePits);
    draw_checkbox("Entrances", &flags.kSaveEntrances);
    ImGui::EndTable();
  }

  if (ImGui::SmallButton(tr("Select all##WorkbenchSaveContent"))) {
    SetAllSaveFlags(true);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Select none##WorkbenchSaveContent"))) {
    SetAllSaveFlags(false);
  }

  ImGui::Separator();
  const auto apply_room_label =
      absl::StrFormat(ICON_MD_SAVE " Apply room 0x%03X", room_id);
  if (on_save_room_ && room_id >= 0 &&
      workbench::DrawActionButton(apply_room_label.c_str(), ImVec2(-1, 0))) {
    on_save_room_(room_id);
  }
  if (on_save_all_rooms_ &&
      workbench::DrawActionButton(ICON_MD_SAVE_ALT " Apply all loaded rooms",
                                  ImVec2(-1, 0))) {
    on_save_all_rooms_();
  }
  ImGui::TextWrapped(
      tr("Apply uses the checked content. File > Save ROM "
         "writes the applied changes to disk."));
}

void DungeonWorkbenchContent::DrawPitDamageControls(int room_id, bool compact) {
  pit_damage_control_rects_ = {};
  if (pit_damage_chooser_room_id_ >= 0 &&
      pit_damage_chooser_room_id_ != room_id) {
    if (ImGui::BeginPopup("##PitDamageSlotChooser")) {
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
    pit_damage_chooser_room_id_ = -1;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  zelda3::PitDamageTable* table =
      get_pit_damage_table_ ? get_pit_damage_table_() : nullptr;
  if (!table) {
    bool enabled = false;
    ImGui::BeginDisabled();
    ImGui::Checkbox(
        compact ? "##PitDamageEnabled" : tr("Pit damage##PitDamageEnabled"),
        &enabled);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(tr("Available after room data loads."));
    }
    return;
  }
  const auto membership = BuildPitDamageMembershipState(
      table, room_id, pit_damage_replacement_room_id_,
      pit_damage_victim_room_id_);
  if (!membership.room_valid) {
    ImGui::TextDisabled(tr("No valid room selected."));
    return;
  }

  const uint16_t current_room = membership.room_id;
  bool room_deals_damage = membership.deals_damage;
  if (ImGui::Checkbox(
          compact ? "##PitDamageEnabled" : tr("Pit damage##PitDamageEnabled"),
          &room_deals_damage)) {
    pit_damage_chooser_room_id_ = room_id;
    ImGui::OpenPopup("##PitDamageSlotChooser");
  }
  {
    gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("checkbox", "PitDamageEnabled");
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(
        "Choose which room gives up or receives a pit-damage slot.");
    if (membership.dirty) {
      ImGui::TextColored(theme.agent.status_warning,
                         "Pending pit damage change");
    }
    if (!pit_damage_status_message_.empty()) {
      ImGui::TextWrapped("%s", pit_damage_status_message_.c_str());
    }
    ImGui::EndTooltip();
  }

  auto show_status = [&]() {
    if (pit_damage_status_message_.empty()) {
      return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(
        pit_damage_status_error_ ? theme.agent.status_error
                                 : theme.agent.status_success,
        "%s %s",
        pit_damage_status_error_ ? ICON_MD_WARNING : ICON_MD_CHECK_CIRCLE,
        pit_damage_status_message_.c_str());
    ImGui::PopTextWrapPos();
  };

  if (!ImGui::BeginPopup("##PitDamageSlotChooser")) {
    return;
  }

  // Toggling requests a membership change. Only the explicit confirmation
  // transfers a fixed-capacity slot; closing the chooser leaves it untouched.
  if (membership.deals_damage) {
    if (!membership.suggested_replacement_room.has_value()) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextDisabled(tr("No available non-damaging room slot."));
      ImGui::PopTextWrapPos();
      show_status();
      ImGui::EndPopup();
      return;
    }
    pit_damage_replacement_room_id_ = *membership.suggested_replacement_room;

    const float pit_input_w = ImGui::GetFontSize() * 6.8f;
    ImGui::TextUnformatted(tr("Move pit damage to room:"));
    ImGui::SetNextItemWidth(pit_input_w);
    auto edit_value = pit_damage_replacement_room_id_;
    if (auto res = gui::InputHexWordEx("##PitDamageReplacementRoom",
                                       &edit_value, pit_input_w, true);
        res.ShouldApply()) {
      const int room_limit =
          table ? table->room_count_limit() : zelda3::kNumberOfRooms;
      pit_damage_replacement_room_id_ =
          std::min<uint16_t>(edit_value, static_cast<uint16_t>(room_limit - 1));
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Replacement room must not already be in the table."));
    }
    const bool replace_clicked =
        ImGui::Button(tr("Disable pit damage##PitDamageReplaceCurrent"));
    pit_damage_control_rects_.replace_current = CaptureLastItemRectForTesting();
    if (replace_clicked) {
      auto status = RemoveCurrentRoomFromPitDamage(
          table, current_room, pit_damage_replacement_room_id_);
      pit_damage_status_error_ = !status.ok();
      pit_damage_status_message_ =
          status.ok()
              ? absl::StrFormat("Room 0x%03X removed; slot now 0x%03X",
                                current_room, pit_damage_replacement_room_id_)
              : std::string(status.message());
      if (status.ok()) {
        if (on_pit_damage_changed_) {
          on_pit_damage_changed_();
        }
        pit_damage_chooser_room_id_ = -1;
        ImGui::CloseCurrentPopup();
      }
    }
  } else {
    if (!membership.suggested_victim_room.has_value()) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextDisabled(tr("No existing pit-damage slot is available."));
      ImGui::PopTextWrapPos();
      show_status();
      ImGui::EndPopup();
      return;
    }
    pit_damage_victim_room_id_ = *membership.suggested_victim_room;

    const float pit_input_w = ImGui::GetFontSize() * 6.8f;
    ImGui::TextUnformatted(tr("Take pit damage from room:"));
    ImGui::SetNextItemWidth(pit_input_w);
    auto edit_value = pit_damage_victim_room_id_;
    if (auto res = gui::InputHexWordEx("##PitDamageVictimRoom", &edit_value,
                                       pit_input_w, true);
        res.ShouldApply()) {
      const int room_limit =
          table ? table->room_count_limit() : zelda3::kNumberOfRooms;
      pit_damage_victim_room_id_ =
          std::min<uint16_t>(edit_value, static_cast<uint16_t>(room_limit - 1));
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("This room will stop dealing pit damage."));
    }
    const bool add_clicked =
        ImGui::Button(tr("Enable pit damage##PitDamageAddCurrent"));
    pit_damage_control_rects_.add_current = CaptureLastItemRectForTesting();
    if (add_clicked) {
      auto status = AddCurrentRoomToPitDamage(table, current_room,
                                              pit_damage_victim_room_id_);
      pit_damage_status_error_ = !status.ok();
      pit_damage_status_message_ =
          status.ok()
              ? absl::StrFormat("Room 0x%03X added; replaced 0x%03X",
                                current_room, pit_damage_victim_room_id_)
              : std::string(status.message());
      if (status.ok()) {
        if (on_pit_damage_changed_) {
          on_pit_damage_changed_();
        }
        pit_damage_chooser_room_id_ = -1;
        ImGui::CloseCurrentPopup();
      }
    }
  }

  ImGui::SameLine();
  if (ImGui::Button(tr("Cancel##PitDamageCancel"))) {
    pit_damage_chooser_room_id_ = -1;
    ImGui::CloseCurrentPopup();
  }
  {
    gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "PitDamageCancel");
  }
  show_status();
  ImGui::EndPopup();
}

DungeonMapPanel* DungeonWorkbenchContent::GetEmbeddedDungeonMap(
    DungeonCanvasViewer& viewer) {
  if (!room_selector_ || !current_room_id_) {
    return nullptr;
  }
  if (!embedded_dungeon_map_) {
    embedded_dungeon_map_ = std::make_unique<DungeonMapPanel>(
        current_room_id_, &room_selector_->mutable_active_rooms(),
        on_room_selected_, viewer.rooms());
    embedded_dungeon_map_->SetRoomIntentCallback(on_room_selected_with_intent_);
    if (*current_room_id_ >= 0) {
      embedded_dungeon_map_->AddRoom(*current_room_id_);
    }
  }
  embedded_dungeon_map_->SetRooms(viewer.rooms());
  embedded_dungeon_map_->SetRenderContextCallback(prepare_room_render_context_);
  if (const auto* project = viewer.project()) {
    embedded_dungeon_map_->SetHackManifest(&project->hack_manifest);
  } else {
    embedded_dungeon_map_->SetHackManifest(nullptr);
  }
  return embedded_dungeon_map_.get();
}

void DungeonWorkbenchContent::DrawDungeonMapPopup(DungeonCanvasViewer& viewer) {
  constexpr const char* kPopupId = "Dungeon Map##WorkbenchDungeonMapPopup";
  if (open_dungeon_map_popup_) {
    const ImVec2 viewport = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(std::min(1040.0f, viewport.x * 0.85f),
                                    std::min(780.0f, viewport.y * 0.85f)),
                             ImGuiCond_Appearing);
    ImGui::OpenPopup(kPopupId);
    open_dungeon_map_popup_ = false;
  }

  bool popup_open = true;
  if (ImGui::BeginPopupModal(kPopupId, &popup_open,
                             ImGuiWindowFlags_NoSavedSettings)) {
    if (!popup_open) {
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    if (auto* map = GetEmbeddedDungeonMap(viewer)) {
      const ImVec2 map_size =
          ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x),
                 std::max(1.0f, ImGui::GetContentRegionAvail().y -
                                    ImGui::GetFrameHeightWithSpacing()));
      if (ImGui::BeginChild("##WorkbenchDungeonMapBody", map_size,
                            ImGuiChildFlags_None)) {
        map->Draw(nullptr);
      }
      ImGui::EndChild();
    } else {
      ImGui::TextDisabled(tr("Dungeon map unavailable"));
    }

    if (workbench::DrawActionButton(ICON_MD_CLOSE " Close", ImVec2(-1, 0))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void DungeonWorkbenchContent::OpenTool(WorkbenchTool tool) {
  if (tool == WorkbenchTool::None) {
    return;
  }
  if (active_tool_ == WorkbenchTool::WallKitStudio &&
      tool != WorkbenchTool::WallKitStudio && wall_kit_studio_panel_) {
    wall_kit_studio_panel_->OnClose();
  }
  active_tool_ = tool;
  if (minecart_track_panel_) {
    minecart_track_panel_->CancelNodePlacement();
    minecart_track_panel_->set_collision_stamping(false);
    minecart_track_panel_->set_canvas_editing(tool ==
                                              WorkbenchTool::MinecartTracks);
  }

  if (ResolveDungeonWorkbenchToolRequestTarget(IsStandaloneToolOpen(tool)) ==
      DungeonWorkbenchToolRequestTarget::kStandaloneWindow) {
    // A pinned or explicitly popped-out tool remains the presentation owner.
    // Re-open/focus it, and never draw the same WindowContent twice.
    CloseToolInspector();
    if (open_and_focus_standalone_tool_) {
      if (WindowContent* content = GetWorkbenchToolContent(tool)) {
        (void)open_and_focus_standalone_tool_(content->GetId());
      }
    }
    return;
  }

  if (tool == WorkbenchTool::WallKitStudio && wall_kit_studio_panel_) {
    inspector_mode_ = InspectorMode::Tools;
    sidebar_mode_ = SidebarMode::Tools;
    narrow_overlay_pane_ = NarrowOverlayPane::kNone;
    return;
  }

  if (tool == WorkbenchTool::ObjectSelector ||
      tool == WorkbenchTool::SpriteEditor ||
      tool == WorkbenchTool::DoorEditor || tool == WorkbenchTool::ItemEditor) {
    CloseToolInspector();
    sidebar_mode_ = tool == WorkbenchTool::SpriteEditor ? SidebarMode::Sprites
                    : tool == WorkbenchTool::DoorEditor ? SidebarMode::Doors
                    : tool == WorkbenchTool::ItemEditor ? SidebarMode::Items
                                                        : SidebarMode::Objects;
    if (narrow_dock_dead_end_) {
      narrow_overlay_pane_ = NarrowOverlayPane::kRightInspector;
    } else {
      layout_state_.show_right_inspector = true;
    }
    right_tab_ = RightInspectorTab::Authoring;
    pending_right_tab_ = RightInspectorTab::Authoring;
    RevealFrameView("place");
    return;
  }

  inspector_mode_ = InspectorMode::Tools;
  sidebar_mode_ = SidebarMode::Tools;
  if (narrow_dock_dead_end_) {
    narrow_overlay_pane_ = NarrowOverlayPane::kRightInspector;
  } else {
    layout_state_.show_right_inspector = true;
  }
  right_tab_ = RightInspectorTab::Authoring;
  pending_right_tab_ = RightInspectorTab::Authoring;
  RevealFrameView("place");
}

WindowContent* DungeonWorkbenchContent::GetWorkbenchToolContent(
    WorkbenchTool tool) const {
  switch (tool) {
    case WorkbenchTool::RoomTags:
      return room_tag_panel_;
    case WorkbenchTool::CustomCollision:
      return custom_collision_panel_;
    case WorkbenchTool::WaterFill:
      return water_fill_panel_;
    case WorkbenchTool::MinecartTracks:
      return minecart_track_panel_;
    case WorkbenchTool::ObjectCoverage:
      return object_coverage_content_;
    case WorkbenchTool::FunMetrics:
      return fun_metrics_content_;
    case WorkbenchTool::WallKitStudio:
      return wall_kit_studio_panel_;
    case WorkbenchTool::ObjectSelector:
      return object_selector_content_;
    case WorkbenchTool::DoorEditor:
      return door_editor_content_;
    case WorkbenchTool::SpriteEditor:
      return sprite_editor_content_;
    case WorkbenchTool::ItemEditor:
      return item_editor_content_;
    case WorkbenchTool::RoomGraphics:
      return room_graphics_content_;
    case WorkbenchTool::Palette:
      return palette_editor_content_;
    case WorkbenchTool::None:
      return nullptr;
  }
  return nullptr;
}

bool DungeonWorkbenchContent::IsWorkbenchToolAvailable(
    WorkbenchTool tool) const {
  return GetWorkbenchToolContent(tool) != nullptr;
}

bool DungeonWorkbenchContent::IsStandaloneToolOpen(WorkbenchTool tool) const {
  WindowContent* content = GetWorkbenchToolContent(tool);
  if (!content || !is_standalone_tool_open_) {
    return false;
  }
  const std::string standalone_id = content->GetId();
  return !standalone_id.empty() && is_standalone_tool_open_(standalone_id);
}

void DungeonWorkbenchContent::CloseToolInspector() {
  if (inspector_mode_ == InspectorMode::Tools) {
    if (active_tool_ == WorkbenchTool::WallKitStudio &&
        wall_kit_studio_panel_) {
      wall_kit_studio_panel_->OnClose();
    }
    if (minecart_track_panel_) {
      minecart_track_panel_->set_collision_stamping(false);
      minecart_track_panel_->CancelNodePlacement();
      minecart_track_panel_->set_canvas_editing(false);
    }
    if (get_viewer_) {
      if (auto* viewer = get_viewer_()) {
        viewer->object_interaction().HandleMouseRelease();
        viewer->object_interaction().CancelPlacement();
        viewer->object_interaction().mode_manager().CancelCurrentMode();
      }
    }
  }
  inspector_mode_ = InspectorMode::Inspect;
  if (sidebar_mode_ == SidebarMode::Tools)
    sidebar_mode_ = SidebarMode::Room;
}

void DungeonWorkbenchContent::RequestModularWorkspace() {
  const int room_id = current_room_id_ ? *current_room_id_ : -1;
  if (open_modular_workspace_ && room_id >= 0) {
    open_modular_workspace_(room_id);
    return;
  }
  if (set_workflow_mode_) {
    set_workflow_mode_(false);
  }
}

DungeonWorkbenchContent::WorkbenchTool
DungeonWorkbenchContent::ResolveActivePopOutTool() const {
  if (inspector_mode_ == InspectorMode::Tools) {
    return active_tool_;
  }
  switch (sidebar_mode_) {
    case SidebarMode::Objects:
      return WorkbenchTool::ObjectSelector;
    case SidebarMode::Sprites:
      return WorkbenchTool::SpriteEditor;
    case SidebarMode::Doors:
      return WorkbenchTool::DoorEditor;
    case SidebarMode::Items:
      return WorkbenchTool::ItemEditor;
    case SidebarMode::Room:
    case SidebarMode::Entrance:
    case SidebarMode::Tools:
    default:
      return active_tool_ != WorkbenchTool::None
                 ? active_tool_
                 : WorkbenchTool::ObjectSelector;
  }
}

bool DungeonWorkbenchContent::CanPopOutActiveTool() const {
  if (!open_and_focus_standalone_tool_) {
    return false;
  }
  const WorkbenchTool tool = ResolveActivePopOutTool();
  WindowContent* content = GetWorkbenchToolContent(tool);
  return content != nullptr && !content->GetId().empty();
}

bool DungeonWorkbenchContent::PopOutActiveTool() {
  const WorkbenchTool tool = ResolveActivePopOutTool();
  WindowContent* content = GetWorkbenchToolContent(tool);
  if (!content || !open_and_focus_standalone_tool_) {
    return false;
  }

  const std::string standalone_id = content->GetId();
  if (standalone_id.empty() ||
      !open_and_focus_standalone_tool_(standalone_id)) {
    return false;
  }

  if (inspector_mode_ == InspectorMode::Tools) {
    CloseToolInspector();
  }
  return true;
}

const char* DungeonWorkbenchContent::GetWorkbenchToolId(
    WorkbenchTool tool) const {
  switch (tool) {
    case WorkbenchTool::RoomTags:
      return "room_tags";
    case WorkbenchTool::CustomCollision:
      return "custom_collision";
    case WorkbenchTool::WaterFill:
      return "water_fill";
    case WorkbenchTool::MinecartTracks:
      return "minecart";
    case WorkbenchTool::ObjectCoverage:
      return "object_coverage";
    case WorkbenchTool::FunMetrics:
      return "fun_metrics";
    case WorkbenchTool::WallKitStudio:
      return "dungeon.wall_kit_studio";
    case WorkbenchTool::ObjectSelector:
      return "object_selector";
    case WorkbenchTool::DoorEditor:
      return "door";
    case WorkbenchTool::SpriteEditor:
      return "sprite";
    case WorkbenchTool::ItemEditor:
      return "item";
    case WorkbenchTool::RoomGraphics:
      return "room_graphics";
    case WorkbenchTool::Palette:
      return "palette";
    case WorkbenchTool::None:
      return "none";
  }
  return "unknown";
}

const char* DungeonWorkbenchContent::GetWorkbenchToolShortLabel(
    WorkbenchTool tool) const {
  switch (tool) {
    case WorkbenchTool::RoomTags:
      return "Room Tags";
    case WorkbenchTool::CustomCollision:
      return "Custom Collision";
    case WorkbenchTool::WaterFill:
      return "Water Fill";
    case WorkbenchTool::MinecartTracks:
      return "Minecart Tracks";
    case WorkbenchTool::ObjectCoverage:
      return "Object Coverage";
    case WorkbenchTool::FunMetrics:
      return "Fun & Difficulty";
    case WorkbenchTool::WallKitStudio:
      return "Wall Kits";
    case WorkbenchTool::ObjectSelector:
      return "Object Selector";
    case WorkbenchTool::DoorEditor:
      return "Door Tools";
    case WorkbenchTool::SpriteEditor:
      return "Sprite Tools";
    case WorkbenchTool::ItemEditor:
      return "Item Tools";
    case WorkbenchTool::RoomGraphics:
      return "Room Graphics";
    case WorkbenchTool::Palette:
      return "Palette";
    case WorkbenchTool::None:
      return "Tool";
  }
  return "Tool";
}

const char* DungeonWorkbenchContent::GetWorkbenchToolUnavailableMessage(
    WorkbenchTool tool) const {
  switch (tool) {
    case WorkbenchTool::RoomTags:
      return "Room tag tools are not available.";
    case WorkbenchTool::CustomCollision:
      return "Custom collision tools are not available.";
    case WorkbenchTool::WaterFill:
      return "Water fill tools are not available.";
    case WorkbenchTool::MinecartTracks:
      return "Minecart track tools are not available.";
    case WorkbenchTool::ObjectCoverage:
      return "Object coverage is not available.";
    case WorkbenchTool::FunMetrics:
      return "Fun & difficulty metrics are not available.";
    case WorkbenchTool::WallKitStudio:
      return "Wall-Kit & Room Studio is not available.";
    case WorkbenchTool::ObjectSelector:
      return "Object selector is not available.";
    case WorkbenchTool::DoorEditor:
      return "Door tools are not available.";
    case WorkbenchTool::SpriteEditor:
      return "Sprite tools are not available.";
    case WorkbenchTool::ItemEditor:
      return "Item tools are not available.";
    case WorkbenchTool::RoomGraphics:
      return "Room graphics tools are not available.";
    case WorkbenchTool::Palette:
      return "Palette tools are not available.";
    case WorkbenchTool::None:
      return "No Workbench tool selected.";
  }
  return "Tool is not available.";
}

void DungeonWorkbenchContent::DrawWorkbenchTool(DungeonCanvasViewer& viewer,
                                                WorkbenchTool tool) {
  const int room_id = viewer.current_room_id();
  auto draw_window_content = [](WindowContent* content,
                                const char* unavailable_message) {
    if (!content) {
      ImGui::TextDisabled("%s", unavailable_message);
      return;
    }
    content->Draw(nullptr);
  };

  ImGui::PushID(GetWorkbenchToolId(tool));
  switch (tool) {
    case WorkbenchTool::RoomTags:
      if (!room_tag_panel_) {
        ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
        break;
      }
      room_tag_panel_->SetCurrentRoomId(room_id);
      room_tag_panel_->Draw(nullptr);
      break;
    case WorkbenchTool::CustomCollision:
      if (!custom_collision_panel_) {
        ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
        break;
      }
      custom_collision_panel_->SetCanvasViewer(&viewer);
      custom_collision_panel_->SetInteraction(&viewer.object_interaction());
      custom_collision_panel_->Draw(nullptr);
      break;
    case WorkbenchTool::WaterFill:
      if (!water_fill_panel_) {
        ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
        break;
      }
      water_fill_panel_->SetCanvasViewer(&viewer);
      water_fill_panel_->SetInteraction(&viewer.object_interaction());
      water_fill_panel_->Draw(nullptr);
      break;
    case WorkbenchTool::MinecartTracks:
      if (!minecart_track_panel_) {
        ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
        break;
      }
      minecart_track_panel_->Draw(nullptr);
      break;
    case WorkbenchTool::ObjectCoverage:
      draw_window_content(object_coverage_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::FunMetrics:
      draw_window_content(fun_metrics_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::WallKitStudio:
      if (!wall_kit_studio_panel_) {
        ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
        break;
      }
      wall_kit_studio_panel_->SetRom(rom_);
      if (wall_kit_studio_panel_->rooms() != viewer.rooms()) {
        wall_kit_studio_panel_->SetRooms(viewer.rooms());
      }
      wall_kit_studio_panel_->SetCurrentRoomId(room_id);
      wall_kit_studio_panel_->SetCanvasViewer(&viewer);
      wall_kit_studio_panel_->Draw(nullptr);
      break;
    case WorkbenchTool::ObjectSelector:
      if (auto* selector =
              dynamic_cast<ObjectSelectorContent*>(object_selector_content_)) {
        selector->DrawInWorkbench();
      } else {
        draw_window_content(object_selector_content_,
                            GetWorkbenchToolUnavailableMessage(tool));
      }
      break;
    case WorkbenchTool::DoorEditor:
      draw_window_content(door_editor_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::SpriteEditor:
      draw_window_content(sprite_editor_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::ItemEditor:
      draw_window_content(item_editor_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::RoomGraphics:
      draw_window_content(room_graphics_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::Palette:
      draw_window_content(palette_editor_content_,
                          GetWorkbenchToolUnavailableMessage(tool));
      break;
    case WorkbenchTool::None:
      ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(tool));
      break;
  }
  ImGui::PopID();
}

void DungeonWorkbenchContent::DrawInspectorToolPicker() {
  constexpr WorkbenchTool tools[] = {
      WorkbenchTool::RoomGraphics,   WorkbenchTool::Palette,
      WorkbenchTool::RoomTags,       WorkbenchTool::CustomCollision,
      WorkbenchTool::WaterFill,      WorkbenchTool::MinecartTracks,
      WorkbenchTool::ObjectCoverage, WorkbenchTool::FunMetrics,
      WorkbenchTool::WallKitStudio};
  const bool pressed = ImGui::Button("Room tools");
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "tool_picker",
                              "Specialized room tools");
  }
  if (pressed)
    ImGui::OpenPopup("##WorkbenchToolPickerPopup");
  if (ImGui::BeginPopup("##WorkbenchToolPickerPopup")) {
    for (const auto tool : tools) {
      const bool available = IsWorkbenchToolAvailable(tool);
      const bool selected = ImGui::MenuItem(
          GetWorkbenchToolShortLabel(tool), nullptr,
          inspector_mode_ == InspectorMode::Tools && active_tool_ == tool,
          available);
      {
        gui::AutoWidgetScope scope("Dungeon/Workbench");
        gui::AutoRegisterLastItem(
            "menu_item", absl::StrFormat("tool_%s", GetWorkbenchToolId(tool)));
      }
      if (selected)
        OpenTool(tool);
    }
    ImGui::EndPopup();
  }
}

void DungeonWorkbenchContent::DrawInspectorToolPanel(
    DungeonCanvasViewer& viewer) {
  const float font_size = ImGui::GetFontSize();
  const ImVec2 btn_pad(std::max(gui::ScaledPx(6.0f), font_size * 0.42f),
                       std::max(gui::ScaledPx(3.0f), font_size * 0.2f));
  const float spacing_x = std::max(gui::ScaledPx(4.0f), font_size * 0.25f);
  gui::StyleVarGuard pad_guard(ImGuiStyleVar_FramePadding, btn_pad);
  gui::StyleVarGuard spacing_guard(
      ImGuiStyleVar_ItemSpacing,
      ImVec2(spacing_x, std::max(gui::ScaledPx(3.0f), font_size * 0.2f)));

  const float line_start_x = ImGui::GetCursorScreenPos().x;
  const float max_right =
      line_start_x +
      std::max(ImGui::GetContentRegionAvail().x, font_size * 6.0f);
  float line_x = line_start_x;
  bool first_btn = true;
  auto place_btn = [&](const char* label) {
    const float btn_w =
        ImGui::CalcTextSize(label, nullptr, true).x + btn_pad.x * 2.0f;
    if (!first_btn && line_x + spacing_x + btn_w <= max_right) {
      ImGui::SameLine();
    } else if (!first_btn) {
      line_x = line_start_x;
    }
    first_btn = false;
  };

  place_btn("Back to Place");
  const bool back = ImGui::Button("Back to Place");
  line_x = ImGui::GetItemRectMax().x;
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "back_to_inspect");
  }
  if (back) {
    CloseToolInspector();
    return;
  }

  const bool can_pop_out =
      IsWorkbenchToolAvailable(active_tool_) && open_and_focus_standalone_tool_;
  place_btn("Pop out");
  ImGui::BeginDisabled(!can_pop_out);
  const bool pop_out = ImGui::Button("Pop out");
  line_x = ImGui::GetItemRectMax().x;
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "pop_out_tool");
  }
  ImGui::EndDisabled();
  if (pop_out && can_pop_out) {
    (void)PopOutActiveTool();
    return;
  }

  if (active_tool_ == WorkbenchTool::WallKitStudio && wall_kit_studio_panel_) {
    if (auto* room_image =
            viewer.PrepareRoomCompositeBitmap(viewer.current_room_id());
        room_image && room_image->texture()) {
      const ImVec2 space = ImGui::GetContentRegionAvail();
      const float side = std::min(space.x, space.y);
      if (side > 0)
        ImGui::Image((ImTextureID)(intptr_t)room_image->texture(),
                     ImVec2(side, side));
    }
    return;
  }

  const char* modular_label = ICON_MD_VIEW_QUILT " Modular Windows";
  const bool can_modular = static_cast<bool>(open_modular_workspace_) ||
                           static_cast<bool>(set_workflow_mode_);
  place_btn(modular_label);
  ImGui::BeginDisabled(!can_modular);
  const bool open_modular = ImGui::Button(modular_label);
  line_x = ImGui::GetItemRectMax().x;
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "modular_windows_tool",
                              "Modular Windows");
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", tr("Switch to Modular Windows (room canvas + object selector)"));
  }
  if (open_modular && can_modular) {
    RequestModularWorkspace();
    return;
  }
  if (IsStandaloneToolOpen(active_tool_)) {
    ImGui::TextDisabled("%s is open in a separate window.",
                        GetWorkbenchToolShortLabel(active_tool_));
    return;
  }
  if (!IsWorkbenchToolAvailable(active_tool_)) {
    ImGui::TextDisabled("%s", GetWorkbenchToolUnavailableMessage(active_tool_));
    return;
  }
  ImGui::SeparatorText(GetWorkbenchToolShortLabel(active_tool_));
  const bool body_open = ImGui::BeginChild(
      "##WorkbenchToolInspectorBody", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
  if (body_open)
    DrawWorkbenchTool(viewer, active_tool_);
  ImGui::EndChild();
}

}  // namespace yaze::editor
