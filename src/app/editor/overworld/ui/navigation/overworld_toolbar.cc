#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"

#include "app/gui/core/ui_config.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/system/commands/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::editor {

namespace {

struct EntityModeButton {
  EntityEditMode mode;
  const char* label;
  const char* tooltip;
};

constexpr EntityModeButton kEntityModeButtons[] = {
    {EntityEditMode::ENTRANCES, "Entrances",
     "Entrances (3)\nOnly entrances respond to hover and drag"},
    {EntityEditMode::EXITS, "Exits",
     "Exits (4)\nOnly exits respond to hover and drag"},
    {EntityEditMode::ITEMS, "Items",
     "Items (5)\nOnly items respond to hover and drag.\n"
     "Arrows nudge the selected item (Shift = 16px), Cmd/Ctrl+D duplicates"},
    {EntityEditMode::SPRITES, "Sprites",
     "Sprites (6)\nOnly sprites respond to hover and drag"},
};

bool ToolButton(const char* label, const char* tooltip, bool active,
                const char* automation_id = nullptr) {
  const bool clicked = gui::ToggleButton(label, active);
  if (automation_id) {
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        std::string("OverworldToolbar/button:") + automation_id, "button",
        ImGui::GetItemID());
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return clicked;
}

constexpr const char* kUnifiedLayoutTip =
    "Show the worlds chosen below on one canvas. Two worlds sit side by side. "
    "All three keep Light World, Dark World below it, and Special World to "
    "the right.";

constexpr const char* kSplitLayoutTip =
    "Show two resizable side-by-side overworld panes (OW | SW) with "
    "independent pan and zoom.\nIncludes quick LW | SW and DW | SW presets "
    "and optional zoom linking.";

constexpr const char* kUnifiedWorldLabels[] = {"LW", "DW", "SW"};
constexpr const char* kUnifiedWorldTips[] = {
    "Light World\nLeft-click: show/hide • Right-click: scroll to world",
    "Dark World (Eon Abyss)\nLeft-click: show/hide • Right-click: scroll to "
    "world",
    "Special World, including the Lyra tail\nLeft-click: show/hide • "
    "Right-click: scroll to world"};

}  // namespace

void OverworldToolbar::DrawUnifiedWorldVisibility(bool in_menu) {
  const OverworldCanvasLayoutMode layout_mode =
      get_layout_mode ? get_layout_mode()
                      : OverworldCanvasLayoutMode::kSingleWorld;
  if (layout_mode != OverworldCanvasLayoutMode::kUnified ||
      !on_set_unified_worlds) {
    return;
  }
  const OverworldWorldVisibility visibility =
      get_unified_worlds ? get_unified_worlds()
                         : OverworldWorldVisibility::All();
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    const bool on = visibility.IsVisible(world);
    std::string tip = tr(kUnifiedWorldTips[world]);
    if (on && visibility.Count() == 1) {
      tip += "\n";
      tip += tr("At least one world stays on the canvas.");
    }
    if (in_menu) {
      if (ImGui::MenuItem(kUnifiedWorldLabels[world], nullptr, on)) {
        on_set_unified_worlds(visibility.WithWorld(world, !on));
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tip.c_str());
      }
      continue;
    }
    if (world > 0) {
      ImGui::SameLine(0, gui::ScaledPx(2.0f));
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    float world_btn_w = gui::ScaledPx(30.0f);
    for (const char* label : kUnifiedWorldLabels) {
      world_btn_w = std::max(world_btn_w, ImGui::CalcTextSize(label).x +
                                              style.FramePadding.x * 2.0f);
    }
    if (gui::ToggleButton(kUnifiedWorldLabels[world], on,
                          ImVec2(world_btn_w, 0.0f))) {
      on_set_unified_worlds(visibility.WithWorld(world, !on));
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        absl::StrFormat("OverworldToolbar/unified-world:%d", world), "button",
        ImGui::GetItemID());
    if (on_world_changed && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
      on_world_changed(world);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tip.c_str());
    }
  }
}

namespace {

float GroupSeparatorWidth() {
  return 2.0f * gui::ScaledPx(6.0f) + std::max(1.0f, gui::ScaledPx(1.0f));
}

float WorldButtonWidth(const char* const* labels, int count) {
  const ImGuiStyle& style = ImGui::GetStyle();
  float width = gui::ScaledPx(30.0f);
  for (int i = 0; i < count; ++i) {
    width = std::max(
        width, ImGui::CalcTextSize(labels[i]).x + style.FramePadding.x * 2.0f);
  }
  return width;
}

void GroupSeparator() {
  const float gap = gui::ScaledPx(6.0f);
  const float inset_y = gui::ScaledPx(3.0f);
  const float thickness = std::max(1.0f, gui::ScaledPx(1.0f));
  ImGui::SameLine(0, gap);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float height = ImGui::GetFrameHeight();
  ImGui::GetWindowDrawList()->AddLineV(pos.x, pos.y + inset_y,
                                       pos.y + height - inset_y,
                                       ImGui::GetColorU32(ImGuiCol_Separator));
  ImGui::Dummy(ImVec2(thickness, 0.0f));
  ImGui::SameLine(0, gap);
}

}  // namespace

std::string OverworldToolbar::DisabledControlReason(std::string_view control_id,
                                                    bool project_terrain,
                                                    bool can_annotate_flag,
                                                    bool is_tail_map) {
  if (control_id == "Story" && project_terrain) {
    return "Story preview unavailable on project terrain maps ($A0-$BF).\n"
           "Switch to a ROM overworld map to preview story states.";
  }
  if (control_id == "Insert Item" && project_terrain) {
    return "Insert Item unavailable on project terrain maps ($A0-$BF).\n"
           "Project terrain stores tiles separately from ROM item tables.";
  }
  if (control_id == "Annotate" && !can_annotate_flag) {
    return "Annotate unavailable: open or bind a project to save map review "
           "notes.";
  }
  if (control_id == "Entities" && project_terrain) {
    return "Entity tools unavailable on project terrain maps ($A0-$BF).\n"
           "Switch to a ROM overworld map to edit entrances, exits, items, or "
           "sprites.";
  }
  if (control_id == "Items" && is_tail_map) {
    return "Items unavailable on Tail Maps (SRAM event storage unallocated)";
  }
  return {};
}

std::string OverworldToolbar::WithHint(const char* text,
                                       const char* shortcut_name) const {
  if (!shortcuts || !shortcut_name) {
    return text;
  }
  const std::string keys = shortcuts->GetDisplayString(shortcut_name);
  if (keys.empty()) {
    return text;
  }
  // Put the hint on the first line: "Zoom In (=)\n<details>".
  std::string result = text;
  const size_t newline = result.find('\n');
  const std::string hint = " (" + keys + ")";
  if (newline == std::string::npos) {
    return result + hint;
  }
  return result.insert(newline, hint);
}

void OverworldToolbar::DrawZoomReadoutButton() {
  if (!get_zoom) {
    return;
  }
  const float current_zoom = get_zoom();
  const int zoom_percent = static_cast<int>(std::lround(current_zoom * 100.0f));
  const std::string label =
      absl::StrFormat("%3d%%##OverworldZoomReset", zoom_percent);
  const bool at_100 = std::fabs(current_zoom - kOverworldDefaultZoom) < 1e-3f;
  {
    gui::ScopedTabularFont tabular_font;
    ImVec4 btn_bg = ImGui::GetStyleColorVec4(at_100 ? ImGuiCol_Button
                                                    : ImGuiCol_ButtonActive);
    btn_bg.w = at_100 ? 0.0f : 0.45f;
    gui::StyleColorGuard zoom_btn(ImGuiCol_Button, btn_bg);
    if (ImGui::Button(label.c_str()) && on_set_zoom) {
      on_set_zoom(kOverworldDefaultZoom);
    }
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "OverworldToolbar/button:ZoomReset", "button", ImGui::GetItemID());
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        at_100 ? "Canvas zoom: 100%% (1:1 true map size).\n"
                 "Right-click: choose zoom preset.\n"
                 "Cmd/Ctrl+wheel or +/-: smooth zoom steps."
               : "Canvas zoom: %d%% (100%% = 1:1 true map size).\n"
                 "Left-click or press 0 / Cmd+0: Reset to 100%% (1:1 true "
                 "size).\n"
                 "Right-click: choose zoom preset.\n"
                 "Cmd/Ctrl+wheel or +/-: smooth zoom steps.",
        zoom_percent);
  }
  if (on_set_zoom && ImGui::BeginPopupContextItem("##OverworldZoomPresets")) {
    const std::string reset_keys =
        shortcuts ? shortcuts->GetDisplayString("overworld.zoom_reset") : "";
    if (ImGui::MenuItem(
            ICON_MD_CENTER_FOCUS_WEAK " Reset to 100% (1:1 true size)",
            reset_keys.empty() ? nullptr : reset_keys.c_str(), at_100)) {
      on_set_zoom(kOverworldDefaultZoom);
    }
    ImGui::SeparatorText(tr("Zoom Presets"));
    {
      gui::ScopedTabularFont tabular_font;
      for (float stop : kOverworldZoomStops) {
        const int stop_pct = static_cast<int>(std::lround(stop * 100.0f));
        const std::string item_label =
            stop_pct == 100 ? absl::StrFormat("%d%% (1:1)", stop_pct)
                            : absl::StrFormat("%d%%", stop_pct);
        const bool selected = std::fabs(current_zoom - stop) < 1e-3f;
        if (ImGui::MenuItem(item_label.c_str(), nullptr, selected)) {
          on_set_zoom(stop);
        }
      }
    }
    if (on_zoom_fit) {
      ImGui::Separator();
      const std::string fit_keys =
          shortcuts ? shortcuts->GetDisplayString("overworld.zoom_fit") : "";
      if (ImGui::MenuItem(ICON_MD_FIT_SCREEN " Zoom to fit world",
                          fit_keys.empty() ? nullptr : fit_keys.c_str())) {
        on_zoom_fit();
      }
    }
    ImGui::EndPopup();
  }
}

void OverworldToolbar::DrawViewControls(bool in_menu) {
  const auto toggle = [&](const char* icon, const char* label,
                          const char* shortcut, const std::function<bool()>& on,
                          const std::function<void()>& flip) {
    if (!on || !flip) {
      return;
    }
    const std::string tip = WithHint(label, shortcut);
    if (in_menu) {
      const std::string keys =
          shortcuts && shortcut ? shortcuts->GetDisplayString(shortcut) : "";
      const std::string title =
          std::string(label).substr(0, std::string(label).find('\n'));
      const std::string item = absl::StrFormat("%s %s", icon, title);
      if (ImGui::MenuItem(item.c_str(), keys.empty() ? nullptr : keys.c_str(),
                          on())) {
        flip();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tip.c_str());
      }
      return;
    }
    if (gui::ToolbarIconButton(icon, tip.c_str(), on())) {
      flip();
    }
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
  };
  const auto action = [&](const char* icon, const char* label,
                          const char* shortcut,
                          const std::function<void()>& run) {
    if (!run) {
      return;
    }
    if (in_menu) {
      const std::string keys =
          shortcuts && shortcut ? shortcuts->GetDisplayString(shortcut) : "";
      const std::string title =
          std::string(label).substr(0, std::string(label).find('\n'));
      const std::string item = absl::StrFormat("%s %s", icon, title);
      if (ImGui::MenuItem(item.c_str(),
                          keys.empty() ? nullptr : keys.c_str())) {
        run();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", WithHint(label, shortcut).c_str());
      }
      return;
    }
    const std::string tip = WithHint(label, shortcut);
    if (gui::ToolbarIconButton(icon, tip.c_str())) {
      run();
    }
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
  };

  if (in_menu && on_set_layout_mode) {
    const OverworldCanvasLayoutMode layout_mode =
        get_layout_mode ? get_layout_mode()
                        : OverworldCanvasLayoutMode::kSingleWorld;
    const bool single_layout =
        layout_mode == OverworldCanvasLayoutMode::kSingleWorld;
    const bool unified_layout =
        layout_mode == OverworldCanvasLayoutMode::kUnified;
    const bool split_layout =
        layout_mode == OverworldCanvasLayoutMode::kSplitView;
    if (ImGui::MenuItem("Single world", nullptr, single_layout)) {
      on_set_layout_mode(OverworldCanvasLayoutMode::kSingleWorld);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Show one overworld block at a time (full editing)");
    }
    if (ImGui::MenuItem("Unified", nullptr, unified_layout)) {
      on_set_layout_mode(OverworldCanvasLayoutMode::kUnified);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr(kUnifiedLayoutTip));
    }
    if (ImGui::MenuItem("Split View", nullptr, split_layout)) {
      on_set_layout_mode(OverworldCanvasLayoutMode::kSplitView);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr(kSplitLayoutTip));
    }
    DrawUnifiedWorldVisibility(/*in_menu=*/true);
    if (split_layout) {
      if (on_split_preset_lw_sw &&
          ImGui::MenuItem("Preset: LW | SW", nullptr,
                          is_split_lw_sw && is_split_lw_sw())) {
        on_split_preset_lw_sw();
      }
      if (on_split_preset_dw_sw &&
          ImGui::MenuItem("Preset: DW | SW", nullptr,
                          is_split_dw_sw && is_split_dw_sw())) {
        on_split_preset_dw_sw();
      }
      if (on_toggle_split_link_zoom &&
          ImGui::MenuItem("Link Zoom", nullptr,
                          is_split_link_zoom && is_split_link_zoom())) {
        on_toggle_split_link_zoom();
      }
    }
    ImGui::Separator();
  }

  toggle(ICON_MD_GRID_4X4, "Grid", "overworld.toggle_grid", is_grid_visible,
         on_toggle_grid);
  toggle(ICON_MD_PLACE, "Entities\nShow entrances, exits, items and sprites",
         "overworld.toggle_entities", are_entities_visible, on_toggle_entities);
  if (in_menu) {
    DrawEntityVisibilityControls(/*in_menu=*/true);
  }
  toggle(ICON_MD_ALT_ROUTE,
         "Flight paths\nShow overworld flight trajectories and drag handles",
         nullptr, is_flight_paths_visible, on_toggle_flight_paths);
  toggle(ICON_MD_FLIGHT_TAKEOFF,
         tr("Fly locations\nShow bird and flute destinations"), nullptr,
         are_fly_locations_visible, on_toggle_fly_locations);
  if (in_menu) {
    ImGui::SeparatorText(tr("Event Overlays"));
  }
  toggle(ICON_MD_AUTO_FIX_NORMAL,
         tr("Preview Event Overlays\nDraw per-map Tile16 event changes"),
         nullptr, is_event_overlay_preview_enabled,
         on_toggle_event_overlay_preview);
  toggle(ICON_MD_EDIT,
         tr("Edit Event Overlay\nPaint or erase Tile16 event changes"), nullptr,
         is_event_overlay_edit_mode, on_toggle_event_overlay_edit);
  if (in_menu) {
    ImGui::SeparatorText(tr("Subscreen Layers"));
  }
  toggle(ICON_MD_FLIP_TO_BACK,
         tr("Background Subscreen\nDraw subscreen layers behind the map"),
         nullptr, is_bg_subscreen_enabled, on_toggle_bg_subscreen);
  toggle(ICON_MD_FLIP_TO_FRONT,
         tr("Foreground Subscreen\nDraw subscreen layers over the map"),
         nullptr, is_fg_subscreen_enabled, on_toggle_fg_subscreen);
  if (on_toggle_annotation_notes) {
    toggle(ICON_MD_COMMENT,
           "Annotation notes\nShow or hide map review marks and notes", nullptr,
           are_annotation_notes_visible, on_toggle_annotation_notes);
  }
  if (on_toggle_diagnostics_overlay) {
    toggle(ICON_MD_TROUBLESHOOT,
           "Diagnostics Overlay\nShow or hide border seam, cliff TileType, "
           "and GFX markers",
           nullptr, is_diagnostics_overlay_visible,
           on_toggle_diagnostics_overlay);
  }
  if (in_menu && on_toggle_player_overlap) {
    const bool enabled =
        !can_toggle_player_overlap || can_toggle_player_overlap();
    const bool active =
        is_player_overlap_enabled && is_player_overlap_enabled();
    {
      gui::DisabledScope disabled(!enabled);
      if (ImGui::MenuItem(ICON_MD_PERSON_SEARCH " Player Overlap", nullptr,
                          active)) {
        on_toggle_player_overlap();
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s",
          enabled
              ? "Inspect Link/Minish terrain coverage and foot collision on "
                "the canvas"
              : "Player Overlap is unavailable in Split View, preview mode, "
                "or while another canvas tool is active.");
    }
  }
  if (in_menu && on_toggle_stride_repeat && is_stride_repeat_mode) {
    if (ImGui::MenuItem(ICON_MD_REPEAT " Stride-Repeat Brush Drag",
                        "Shift+drag", is_stride_repeat_mode())) {
      on_toggle_stride_repeat();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Default is Free 1-tile drag painting.\n"
          "Enable Stride-Repeat (or hold Shift while dragging a multi-tile "
          "brush) to lock an axis and stamp at brush width/height intervals.");
    }
  }
  if (in_menu) {
    ImGui::Separator();
  }
  action(ICON_MD_ZOOM_OUT,
         "Zoom out\nCmd/Ctrl+wheel zooms smoothly through 100% (1:1)",
         "overworld.zoom_out", on_zoom_out);
  if (!in_menu && get_zoom) {
    DrawZoomReadoutButton();
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
  }
  action(ICON_MD_ZOOM_IN,
         "Zoom in\nCmd/Ctrl+wheel zooms smoothly through 100% (1:1)",
         "overworld.zoom_in", on_zoom_in);
  if (in_menu && on_set_zoom) {
    const float current_zoom = get_zoom ? get_zoom() : kOverworldDefaultZoom;
    const bool at_100 = std::fabs(current_zoom - kOverworldDefaultZoom) < 1e-3f;
    const std::string reset_keys =
        shortcuts ? shortcuts->GetDisplayString("overworld.zoom_reset") : "";
    if (ImGui::MenuItem(
            ICON_MD_CENTER_FOCUS_WEAK " Reset to 100% (1:1 true size)",
            reset_keys.empty() ? nullptr : reset_keys.c_str(), at_100)) {
      on_set_zoom(kOverworldDefaultZoom);
    }
    if (ImGui::BeginMenu(ICON_MD_SEARCH " Zoom Presets")) {
      gui::ScopedTabularFont tabular_font;
      for (float stop : kOverworldZoomStops) {
        const int stop_pct = static_cast<int>(std::lround(stop * 100.0f));
        const std::string item_label =
            stop_pct == 100 ? absl::StrFormat("%d%% (1:1)", stop_pct)
                            : absl::StrFormat("%d%%", stop_pct);
        const bool selected = std::fabs(current_zoom - stop) < 1e-3f;
        if (ImGui::MenuItem(item_label.c_str(), nullptr, selected)) {
          on_set_zoom(stop);
        }
      }
      ImGui::EndMenu();
    }
  }
  action(ICON_MD_FIT_SCREEN, "Zoom to fit world", "overworld.zoom_fit",
         on_zoom_fit);
  action(ICON_MD_CENTER_FOCUS_STRONG, "Center on selected map",
         "overworld.center_map", on_center_map);
}

void OverworldToolbar::DrawEntityVisibilityControls(bool in_menu) {
  const bool has_master = static_cast<bool>(on_toggle_entities);
  const bool has_filters =
      static_cast<bool>(get_entity_visibility && on_set_entity_visibility);
  if (!has_master && !has_filters) {
    return;
  }

  const bool entities_on = !are_entities_visible || are_entities_visible();
  const OverworldEntityVisibility vis =
      has_filters ? get_entity_visibility() : OverworldEntityVisibility::All();

  const auto trigger_show_all = [&]() {
    if (on_show_all_entities) {
      on_show_all_entities();
      return;
    }
    if (on_set_entity_visibility) {
      auto all = OverworldEntityVisibility::All();
      all.labels = vis.labels;
      on_set_entity_visibility(all);
    }
    if (!entities_on && on_toggle_entities) {
      on_toggle_entities();
    }
  };

  if (in_menu) {
    if (!has_filters) {
      return;
    }
    if (ImGui::BeginMenu(ICON_MD_FILTER_LIST " Entity Types")) {
      OverworldEntityVisibility next = vis;
      bool changed = false;
      changed |= ImGui::MenuItem(tr("Labels"), nullptr, &next.labels);
      ImGui::Separator();
      changed |= ImGui::MenuItem(ICON_MD_PEST_CONTROL_RODENT " Sprites",
                                 nullptr, &next.sprites);
      changed |= ImGui::MenuItem(ICON_MD_GRASS " Items", nullptr, &next.items);
      changed |= ImGui::MenuItem(ICON_MD_DOOR_FRONT " Entrances", nullptr,
                                 &next.entrances);
      changed |=
          ImGui::MenuItem(ICON_MD_CYCLONE " Holes", nullptr, &next.holes);
      changed |=
          ImGui::MenuItem(ICON_MD_DOOR_BACK " Exits", nullptr, &next.exits);
      changed |= ImGui::MenuItem(ICON_MD_FLIGHT_TAKEOFF " Warps", nullptr,
                                 &next.warps);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Bird/flute fly locations and Lyra flight points");
      }
      if (changed) {
        on_set_entity_visibility(next);
      }
      ImGui::Separator();
      const bool all_shown = entities_on && vis.AllEnabled();
      if (ImGui::MenuItem("Show All", nullptr, false, !all_shown)) {
        trigger_show_all();
      }
      ImGui::EndMenu();
    }
    return;
  }

  const float small_gap = gui::ScaledPx(2.0f);
  if (has_master) {
    ImGui::SameLine(0, small_gap);
    const char* eye_label = entities_on ? ICON_MD_VISIBILITY "##EntitiesEye"
                                        : ICON_MD_VISIBILITY_OFF
                                "##EntitiesEye";
    if (gui::ToggleButton(eye_label, entities_on)) {
      on_toggle_entities();
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/toggle:EntitiesVisibility", "button",
        ImGui::GetItemID());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      std::string tip;
      if (!entities_on) {
        tip = WithHint(
            "Entities: Hidden\nPer-type filters are preserved while hidden",
            "overworld.toggle_entities");
      } else if (!has_filters || vis.AllEnabled()) {
        tip = WithHint("Entities: Visible (all types)",
                       "overworld.toggle_entities");
      } else {
        const std::string base = absl::StrFormat(
            "Entities: Visible (%d/%d types)", vis.EnabledCount(),
            OverworldEntityVisibility::kTypeCount);
        tip = WithHint(base.c_str(), "overworld.toggle_entities");
      }
      ImGui::SetTooltip("%s", tip.c_str());
    }
  }

  if (!has_filters) {
    return;
  }

  ImGui::SameLine(0, small_gap);
  const bool filtered = !vis.AllEnabled();
  if (gui::ToggleButton(ICON_MD_FILTER_LIST "##EntityTypeFilters", filtered)) {
    ImGui::OpenPopup("EntityTypeVisibilityPopup");
  }
  gui::WidgetIdRegistry::Instance().RegisterWidget(
      "OverworldToolbar/button:EntityTypeFilters", "button",
      ImGui::GetItemID());
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "Entity visibility filters (%d/%d shown)\n"
        "Toggle Sprites, Items, Entrances, Holes, Exits, and Warps "
        "independently",
        vis.EnabledCount(), OverworldEntityVisibility::kTypeCount);
  }

  if (ImGui::BeginPopup("EntityTypeVisibilityPopup")) {
    ImGui::TextDisabled("Entity Visibility");
    if (has_master) {
      bool master = entities_on;
      if (ImGui::Checkbox("Show Entities##MasterEntities", &master)) {
        on_toggle_entities();
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldToolbar/checkbox:MasterEntities", "checkbox",
          ImGui::GetItemID());
      if (!entities_on) {
        ImGui::TextDisabled("Master off (filters preserved)");
      }
      ImGui::Separator();
    }

    OverworldEntityVisibility next = vis;
    bool changed = false;
    const auto filter_row = [&](const char* label, const char* widget_key,
                                bool* flag, const char* tooltip = nullptr) {
      if (ImGui::Checkbox(label, flag)) {
        changed = true;
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          std::string("OverworldToolbar/filter:") + widget_key, "checkbox",
          ImGui::GetItemID());
      if (tooltip && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
      }
    };
    filter_row("Labels##EntityLabels", "labels", &next.labels,
               "Show names on the map. Hover details stay available.");
    ImGui::Separator();
    filter_row(ICON_MD_PEST_CONTROL_RODENT " Sprites##EntityFilterSprites",
               "sprites", &next.sprites);
    filter_row(ICON_MD_GRASS " Items##EntityFilterItems", "items", &next.items);
    filter_row(ICON_MD_DOOR_FRONT " Entrances##EntityFilterEntrances",
               "entrances", &next.entrances);
    filter_row(ICON_MD_CYCLONE " Holes##EntityFilterHoles", "holes",
               &next.holes);
    filter_row(ICON_MD_DOOR_BACK " Exits##EntityFilterExits", "exits",
               &next.exits);
    filter_row(ICON_MD_FLIGHT_TAKEOFF " Warps##EntityFilterWarps", "warps",
               &next.warps, "Bird/flute fly locations and Lyra flight points");
    if (changed) {
      on_set_entity_visibility(next);
    }

    ImGui::Separator();
    const bool all_shown = entities_on && vis.AllEnabled();
    {
      gui::DisabledScope all_disabled(all_shown);
      if (ImGui::SmallButton("Show All##EntityFilterShowAll")) {
        trigger_show_all();
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldToolbar/button:ShowAllEntities", "button",
          ImGui::GetItemID());
    }
    ImGui::EndPopup();
  }
}

void OverworldToolbar::Draw(int& current_world, int& current_map,
                            bool& current_map_lock, EditingMode& current_mode,
                            EntityEditMode& entity_edit_mode,
                            WorkspaceWindowManager* window_manager, Rom* rom,
                            zelda3::Overworld* overworld,
                            project::YazeProject* project, int game_state,
                            const std::function<void()>& draw_appearance) {
  if (!overworld || !overworld->is_loaded() || !window_manager || !rom) {
    return;
  }
  const bool project_terrain = !overworld->is_lyra_preview() && project &&
                               !project->lyra_terrain_file.empty() &&
                               current_map >= 0xA0 && current_map < 0xC0;
  if (!project_terrain && !overworld->overworld_map(current_map)) {
    return;
  }

  const float avail = ImGui::GetContentRegionAvail().x;
  const float right_edge = ImGui::GetCursorScreenPos().x + avail;
  const bool tiny = avail < ImGui::GetFontSize() * 38.0f;

  gui::StyleVarGuard toolbar_style_guard(
      {{ImGuiStyleVar_FramePadding, gui::ScaledSize(4.0f, 3.0f)},
       {ImGuiStyleVar_ItemSpacing, gui::ScaledSize(4.0f, 4.0f)}});
  gui::IdScope toolbar_id("OverworldToolbar");

  // --- World -----------------------------------------------------------------
  const OverworldCanvasLayoutMode layout_mode =
      get_layout_mode ? get_layout_mode()
                      : OverworldCanvasLayoutMode::kSingleWorld;
  const bool single_layout =
      layout_mode == OverworldCanvasLayoutMode::kSingleWorld;
  const bool unified_layout =
      layout_mode == OverworldCanvasLayoutMode::kUnified;
  const bool split_layout =
      layout_mode == OverworldCanvasLayoutMode::kSplitView;

  static constexpr const char* kWorldButtons[] = {"LW", "DW", "SW"};
  static constexpr const char* kWorldShortcuts[] = {"overworld.world_light",
                                                    "overworld.world_dark",
                                                    "overworld.world_special"};
  const bool show_minish = can_open_minish && can_open_minish();
  const bool editing_minish = show_minish && minish_active && minish_active();
  if (!tiny || editing_minish) {
    if (!editing_minish && unified_layout && on_set_unified_worlds) {
      DrawUnifiedWorldVisibility(/*in_menu=*/false);
    } else if (!editing_minish && split_layout) {
      const bool lw_sw = is_split_lw_sw && is_split_lw_sw();
      if (ToolButton("LW|SW", "Set Left = Light World, Right = Special World",
                     lw_sw) &&
          on_split_preset_lw_sw) {
        on_split_preset_lw_sw();
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldSplitView/button:PresetLwSw", "button", ImGui::GetItemID());

      ImGui::SameLine(0, gui::ScaledPx(2.0f));
      const bool dw_sw = is_split_dw_sw && is_split_dw_sw();
      if (ToolButton("DW|SW", "Set Left = Dark World, Right = Special World",
                     dw_sw) &&
          on_split_preset_dw_sw) {
        on_split_preset_dw_sw();
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldSplitView/button:PresetDwSw", "button", ImGui::GetItemID());

      ImGui::SameLine(0, gui::ScaledPx(2.0f));
      const bool link_zoom = is_split_link_zoom && is_split_link_zoom();
      if (ToolButton(ICON_MD_LINK, "Link Zoom: synchronize Left and Right zoom",
                     link_zoom) &&
          on_toggle_split_link_zoom) {
        on_toggle_split_link_zoom();
      }
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldSplitView/toggle:LinkZoom", "button", ImGui::GetItemID());
    } else {
      const float world_btn_w = WorldButtonWidth(kWorldButtons, 3);
      for (int world_index = 0; world_index < 3; ++world_index) {
        if (world_index > 0) {
          ImGui::SameLine(0, gui::ScaledPx(2.0f));
        }
        if (gui::ToggleButton(kWorldButtons[world_index],
                              !editing_minish && current_world == world_index,
                              ImVec2(world_btn_w, 0.0f)) &&
            on_world_changed) {
          on_world_changed(world_index);
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("OverworldToolbar/world:%d", world_index), "button",
            ImGui::GetItemID());
        if (ImGui::IsItemHovered()) {
          std::string tip =
              WithHint(kWorldNames[world_index], kWorldShortcuts[world_index]);
          if (world_index == 2 && overworld != nullptr &&
              overworld->oost_header().has_value() &&
              !overworld->HasWorld2Tile16Bank()) {
            tip +=
                "\n\nTile16 bank: shared with Light World (OOST World-2 "
                "inactive). New Special definitions consume LW IDs.";
          } else if (world_index >= 0 && overworld != nullptr &&
                     overworld->HasDedicatedWorldTile16(world_index)) {
            tip += "\n\nTile16 bank: ";
            tip += overworld->Tile16BankLabelForWorld(world_index);
          }
          ImGui::SetTooltip("%s", tip.c_str());
        }
      }
    }
  }
  if (show_minish && (!tiny || editing_minish)) {
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
    if (gui::ToggleButton("Minish", editing_minish) && !editing_minish &&
        on_open_minish)
      on_open_minish();
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/world:minish", "button", ImGui::GetItemID());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Minish World project terrain");
    if (editing_minish || (minish_active && minish_active()))
      return;
  }
  const bool inline_layout_toggle = avail >= gui::ScaledPx(820.0f);
  if (inline_layout_toggle && on_set_layout_mode) {
    ImGui::SameLine(0, gui::ScaledPx(6.0f));
    static constexpr const char* kLayoutShortLabels[] = {"Single", "Unified",
                                                         "Split"};
    const int layout_idx = std::clamp(static_cast<int>(layout_mode), 0, 2);
    const ImGuiStyle& style = ImGui::GetStyle();
    float layout_width = gui::ScaledPx(82.0f);
    for (const char* label : kLayoutShortLabels) {
      layout_width = std::max(layout_width, ImGui::CalcTextSize(label).x +
                                                style.FramePadding.x * 2.0f +
                                                ImGui::GetFrameHeight());
    }
    ImGui::SetNextItemWidth(layout_width);
    if (ImGui::BeginCombo("##LayoutMode", kLayoutShortLabels[layout_idx])) {
      if (ImGui::MenuItem("Single world", nullptr, single_layout)) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kSingleWorld);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Show one overworld block at a time (full editing)");
      }
      if (ImGui::MenuItem("Unified", nullptr, unified_layout)) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kUnified);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr(kUnifiedLayoutTip));
      }
      if (ImGui::MenuItem("Split View", nullptr, split_layout)) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kSplitView);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tr(kSplitLayoutTip));
      }
      ImGui::EndCombo();
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/combo:LayoutMode", "combobox", ImGui::GetItemID());
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Canvas layout: Single world, Unified overview, or Split View");
    }
  }

  // --- Map -------------------------------------------------------------------
  if (!tiny)
    GroupSeparator();
  const auto metadata = BuildOverworldMapMetadata(*overworld, rom, project,
                                                  current_map, game_state);
  {
    gui::ScopedTabularFont tabular_font;
    if (ImGui::Button(metadata.map_id_label.c_str()) &&
        on_open_map_properties) {
      on_open_map_properties();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s\n%s\nClick this button or double-click the canvas map for "
        "properties.\n"
        "%s / %s: adjacent map",
        metadata.map_title.c_str(), metadata.area_size_label.c_str(),
        WithHint("Previous", "overworld.map_left").c_str(),
        WithHint("Next", "overworld.map_right").c_str());
  }
  if (current_map >= 0xA0 && current_map < 0xC0) {
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_INFO);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Tail Map ($A0-$BF) • Entity Limits:\n"
          "• Items: Disabled (SRAM event storage $7EF000-$7EF4FF unallocated)\n"
          "• Exits: 1 free slot (full links need exit table v2)\n"
          "• Entrances: Trigger table v2 in development (Phase P2)\n"
          "• Sprites: Draft state (actor compilation needed for ROM)");
    }
  }
  ImGui::SameLine(0, gui::ScaledPx(2.0f));
  const std::string pin_tip =
      current_map_lock
          ? WithHint(
                "Unpin map\nClicks and keyboard navigation still change it",
                "overworld.toggle_lock")
          : WithHint("Pin map\nHold this map across world changes",
                     "overworld.toggle_lock");
  if (gui::ThemedIconButton(
          current_map_lock ? ICON_MD_PUSH_PIN : ICON_MD_GPS_FIXED,
          pin_tip.c_str(),
          ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()),
          current_map_lock)) {
    current_map_lock = !current_map_lock;
  }

  // Keep frequent map properties visible even when secondary tools overflow.
  {
    gui::DisabledScope story_disabled(project_terrain);
    ImGui::SameLine(0, gui::ScaledPx(4.0f));
    const std::string story_label = absl::StrFormat("Story %d", game_state);
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("Story 0").x +
                            ImGui::GetFrameHeight() + gui::ScaledPx(8.0f));
    const bool story_open = ImGui::BeginCombo("##Story", story_label.c_str());
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/combo:Story", "combobox", ImGui::GetItemID());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (project_terrain) {
        ImGui::SetTooltip(
            "%s", DisabledControlReason("Story", /*project_terrain=*/true,
                                        /*can_annotate_flag=*/true,
                                        /*is_tail_map=*/false)
                      .c_str());
      } else {
        ImGui::SetTooltip(
            "Story part to preview. Changes the active sprite set, "
            "sprite graphics and sprite palettes. "
            "Shared item placements stay the same.");
      }
    }
    if (story_open) {
      for (int state = 0; state < 3; ++state) {
        const std::string label =
            absl::StrFormat("%d — %s", state, kGameStateNames[state]);
        if (ImGui::Selectable(label.c_str(), game_state == state) &&
            on_story_changed) {
          on_story_changed(state);
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            absl::StrFormat("OverworldToolbar/story:%d", state), "selectable",
            ImGui::GetItemID());
      }
      ImGui::EndCombo();
    }
    if (draw_appearance) {
      ImGui::SameLine(0, gui::ScaledPx(4.0f));
      draw_appearance();
    }
  }

  const char* entity_label = "Entities";
  for (const auto& button : kEntityModeButtons) {
    if (entity_edit_mode == button.mode) {
      entity_label = button.label;
    }
  }
  const auto button_width = [](const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x +
           ImGui::GetStyle().FramePadding.x * 2.0f;
  };
  // Match the actual buttons and gaps below. Shorten secondary labels before
  // moving tools into overflow; input fields do not imply a narrow toolbar.
  const float small_gap = gui::ScaledPx(2.0f);
  const auto drawing_width = [&](bool compact_labels) {
    return button_width(ICON_MD_MOUSE) + button_width(ICON_MD_DRAW) +
           button_width(ICON_MD_FORMAT_COLOR_FILL) +
           button_width(compact_labels ? ICON_MD_GRASS
                                       : ICON_MD_GRASS " Insert Item") +
           (on_toggle_annotate ? button_width(ICON_MD_EDIT_NOTE) + small_gap
                               : 0.0f) +
           3.0f * small_gap;
  };
  const auto tools_width = [&](bool compact_labels) {
    float diag_w = 0.0f;
    if (on_toggle_diagnostics_overlay) {
      diag_w = small_gap + button_width(ICON_MD_TROUBLESHOOT);
    }
    float entity_vis_w = 0.0f;
    if (on_toggle_entities) {
      entity_vis_w +=
          small_gap + std::max(button_width(ICON_MD_VISIBILITY),
                               button_width(ICON_MD_VISIBILITY_OFF));
    }
    if (get_entity_visibility && on_set_entity_visibility) {
      entity_vis_w += small_gap + button_width(ICON_MD_FILTER_LIST);
    }
    return 3.0f * GroupSeparatorWidth() + drawing_width(compact_labels) +
           button_width(compact_labels ? ICON_MD_PLACE : entity_label) +
           entity_vis_w +
           button_width(compact_labels ? ICON_MD_VISIBILITY : "View") +
           small_gap +
           button_width(compact_labels ? ICON_MD_WINDOW : "Windows") + diag_w;
  };
  const float remaining = right_edge - ImGui::GetItemRectMax().x;
  const bool compact = tools_width(false) > remaining;
  // Tiny docks (< 38em) or truly tight tool rows move secondary actions into
  // ToolsOverflow. Medium docks (>= 680px) keep View inline with Single/Unified/
  // Split access without forcing tools into overflow.
  const bool overflow = tiny || tools_width(true) > remaining;
  if (overflow) {
    ImGui::SameLine(0, gui::ScaledPx(4.0f));
    if (ToolButton(ICON_MD_MORE_HORIZ, "Drawing tools and map options", false,
                   "Tools")) {
      ImGui::OpenPopup("ToolsOverflow");
    }
    if (!ImGui::BeginPopup("ToolsOverflow")) {
      return;
    }
    if (tiny) {
      for (int world = 0; world < 3; ++world) {
        if (ImGui::MenuItem(kWorldNames[world], nullptr,
                            current_world == world) &&
            on_world_changed) {
          on_world_changed(world);
        }
      }
      if (show_minish && ImGui::MenuItem("Minish World") && on_open_minish)
        on_open_minish();
      ImGui::Separator();
    }
    if (tiny || !inline_layout_toggle) {
      if (ImGui::MenuItem("Single world", nullptr, single_layout) &&
          on_set_layout_mode) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kSingleWorld);
      }
      if (ImGui::MenuItem("Unified", nullptr, unified_layout) &&
          on_set_layout_mode) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kUnified);
      }
      if (ImGui::MenuItem("Split View", nullptr, split_layout) &&
          on_set_layout_mode) {
        on_set_layout_mode(OverworldCanvasLayoutMode::kSplitView);
      }
      DrawUnifiedWorldVisibility(/*in_menu=*/true);
      ImGui::Separator();
    }
  } else {
    GroupSeparator();
  }
  // --- Tool ------------------------------------------------------------------
  const auto set_mode = [&](EditingMode mode) {
    if (on_set_mode) {
      on_set_mode(mode);
    } else {
      current_mode = mode;
    }
  };
  if (ToolButton(ICON_MD_MOUSE,
                 "Select (1)\nLeft-drag empty map: pan   Middle-drag: pan\n"
                 "Drag entities to move them   Right-click: map menu\n"
                 "Double-click a map: Map Properties",
                 current_mode == EditingMode::MOUSE, "Select")) {
    set_mode(EditingMode::MOUSE);
  }
  ImGui::SameLine(0, gui::ScaledPx(2.0f));
  const std::string brush_tip = WithHint(
      "Brush (2)\nLeft-drag: free 1-tile paint   Shift+left-drag: axis-locked "
      "stride repeat\n"
      "Right-click: sample tile16 (or I)   Right-drag: capture a brush\n"
      "[ / ]: previous / next tile16   Shift+Right-click: map menu",
      "overworld.brush_toggle");
  if (ToolButton(ICON_MD_DRAW, brush_tip.c_str(),
                 current_mode == EditingMode::DRAW_TILE, "Paint")) {
    set_mode(EditingMode::DRAW_TILE);
  }
  if (on_toggle_stride_repeat && is_stride_repeat_mode &&
      ImGui::BeginPopupContextItem("##BrushDragModeMenu")) {
    const bool stride_on = is_stride_repeat_mode();
    if (ImGui::MenuItem("Free Drag (Default)", nullptr, !stride_on) &&
        stride_on) {
      on_toggle_stride_repeat();
    }
    if (ImGui::MenuItem("Stride-Repeat Drag", "Shift+drag", stride_on) &&
        !stride_on) {
      on_toggle_stride_repeat();
    }
    ImGui::EndPopup();
  }
  ImGui::SameLine(0, gui::ScaledPx(2.0f));
  const std::string fill_tip = WithHint(
      "Fill screen\nClick fills the 32x32 screen under the cursor\n"
      "Right-click: sample tile16   Shift+Right-click: map menu",
      "overworld.fill");
  if (ToolButton(ICON_MD_FORMAT_COLOR_FILL, fill_tip.c_str(),
                 current_mode == EditingMode::FILL_TILE, "Fill")) {
    set_mode(EditingMode::FILL_TILE);
  }
  {
    gui::DisabledScope insert_disabled(project_terrain);
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
    const std::string insert_tip =
        project_terrain
            ? DisabledControlReason("Insert Item", /*project_terrain=*/true,
                                    /*can_annotate_flag=*/true,
                                    /*is_tail_map=*/false)
            : std::string(
                  "Pick an item from the list, then click the map to place it");
    if (ToolButton(compact ? ICON_MD_GRASS : ICON_MD_GRASS " Insert Item",
                   insert_tip.c_str(), false, "Insert Item")) {
      if (on_insert_item) {
        on_insert_item();
      }
    }
  }
  if (on_toggle_annotate) {
    const int open_notes =
        get_open_annotation_count ? get_open_annotation_count() : 0;
    const bool annotate_allowed = !can_annotate || can_annotate();
    const std::string annotate_tip =
        !annotate_allowed
            ? DisabledControlReason("Annotate", project_terrain,
                                    /*can_annotate_flag=*/false,
                                    /*is_tail_map=*/false)
            : (open_notes > 0
                   ? absl::StrFormat("Annotate (%d open)\nDraw review marks "
                                     "and notes on the map",
                                     open_notes)
                   : std::string(
                         "Annotate\nDraw review marks and notes on the map"));
    gui::DisabledScope annotate_disabled(!annotate_allowed);
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
    if (ToolButton(ICON_MD_EDIT_NOTE, annotate_tip.c_str(),
                   is_annotating && is_annotating(), "Annotate")) {
      on_toggle_annotate();
    }
  }
  {
    gui::DisabledScope entity_disabled(project_terrain);

    // --- Entity modes --------------------------------------------------------
    GroupSeparator();
    if (ImGui::Button(compact ? ICON_MD_PLACE : entity_label)) {
      ImGui::OpenPopup("EntityTools");
    }
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/button:Entities", "button", ImGui::GetItemID());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (project_terrain) {
        ImGui::SetTooltip(
            "%s", DisabledControlReason("Entities", /*project_terrain=*/true,
                                        /*can_annotate_flag=*/true,
                                        /*is_tail_map=*/false)
                      .c_str());
      } else {
        ImGui::SetTooltip(
            "Choose which entities respond to hover and drag.\n"
            "Entrances (3), exits (4), items (5), sprites (6).");
      }
    }
    if (ImGui::BeginPopup("EntityTools")) {
      const auto choose = [&](EntityEditMode mode) {
        if (on_set_entity_mode) {
          on_set_entity_mode(mode);
        } else {
          entity_edit_mode = mode;
        }
      };
      if (ImGui::MenuItem("All entities", nullptr,
                          entity_edit_mode == EntityEditMode::NONE)) {
        choose(EntityEditMode::NONE);
      }
      for (const auto& button : kEntityModeButtons) {
        const bool disabled_for_tail =
            (current_map >= 0xA0 && current_map < 0xC0) &&
            button.mode == EntityEditMode::ITEMS;
        {
          gui::DisabledScope tail_disabled(disabled_for_tail);
          if (ImGui::MenuItem(button.label, nullptr,
                              entity_edit_mode == button.mode)) {
            choose(button.mode);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (disabled_for_tail) {
              ImGui::SetTooltip(
                  "%s", DisabledControlReason("Items", project_terrain,
                                              /*can_annotate_flag=*/true,
                                              /*is_tail_map=*/true)
                            .c_str());
            } else {
              ImGui::SetTooltip("%s", button.tooltip);
            }
          }
        }
      }
      ImGui::EndPopup();
    }
  }
  DrawEntityVisibilityControls(/*in_menu=*/false);

  // Secondary display controls stay in a named menu, leaving space for tools.
  GroupSeparator();
  const size_t session_id = window_manager->GetActiveSessionId();
  if (ToolButton(compact ? ICON_MD_VISIBILITY : "View",
                 "Grid, entities, layers, and zoom", false, "View")) {
    ImGui::OpenPopup("OverworldViewMenu");
  }
  if (ImGui::BeginPopup("OverworldViewMenu")) {
    DrawViewControls(/*in_menu=*/true);
    ImGui::EndPopup();
  }
  ImGui::SameLine(0, gui::ScaledPx(2.0f));
  if (ToolButton(compact ? ICON_MD_WINDOW : "Windows",
                 "Open overworld editing windows", false, "Windows")) {
    ImGui::OpenPopup("OverworldWindowsPopup");
  }
  if (on_toggle_diagnostics_overlay) {
    ImGui::SameLine(0, gui::ScaledPx(2.0f));
    const bool diag_on =
        is_diagnostics_overlay_visible && is_diagnostics_overlay_visible();
    if (ToolButton(ICON_MD_TROUBLESHOOT,
                   "Diagnostics Overlay\nShow or hide seam, cliff TileType, "
                   "and GFX integrity markers\nRight-click to open "
                   "Diagnostics Inspector",
                   diag_on, "Diagnostics")) {
      on_toggle_diagnostics_overlay();
    }
    if (on_open_diagnostics_panel &&
        ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
      on_open_diagnostics_panel();
    }
  }
  if (ImGui::BeginPopup("OverworldWindowsPopup")) {
    const auto item = [&](const char* label, const char* panel_id,
                          const char* shortcut_name) {
      const std::string keys = shortcuts && shortcut_name
                                   ? shortcuts->GetDisplayString(shortcut_name)
                                   : "";
      if (ImGui::MenuItem(label, keys.empty() ? nullptr : keys.c_str(),
                          window_manager->IsWindowOpen(panel_id))) {
        const bool opening = !window_manager->IsWindowOpen(panel_id);
        window_manager->ToggleWindow(session_id, panel_id);
        if (opening && panel_id == OverworldPanelIds::kItemList &&
            on_set_entity_mode) {
          on_set_entity_mode(EntityEditMode::ITEMS);
        }
      }
    };
    ImGui::SeparatorText(tr("Map & Entities"));
    item(ICON_MD_TUNE " Map Properties", OverworldPanelIds::kMapProperties,
         nullptr);
    item(ICON_MD_LIST " Item List", OverworldPanelIds::kItemList,
         "overworld.toggle_item_list");
    item(ICON_MD_ALT_ROUTE " Flight Paths", OverworldPanelIds::kFlightPaths,
         nullptr);
    ImGui::SeparatorText(tr("Tiles & Graphics"));
    item(ICON_MD_GRID_ON " Tile16", OverworldPanelIds::kTile16Selector,
         nullptr);
    item(ICON_MD_EDIT " Tile16 Editor", OverworldPanelIds::kTile16Editor,
         "overworld.toggle_tile16_editor");
    item(ICON_MD_INVENTORY_2 " Tile16 Inventory",
         OverworldPanelIds::kTile16Inventory, nullptr);
    item(ICON_MD_GRID_VIEW " Tile8", OverworldPanelIds::kTile8Selector,
         nullptr);
    item(ICON_MD_IMAGE " Graphics", OverworldPanelIds::kAreaGraphics, nullptr);
    item(ICON_MD_LAYERS " GFX Groups", OverworldPanelIds::kGfxGroups, nullptr);
    ImGui::SeparatorText(tr("Workspace & Analysis"));
    item(ICON_MD_TROUBLESHOOT " Diagnostics", OverworldPanelIds::kDiagnostics,
         nullptr);
    item(ICON_MD_AUTO_FIX_HIGH " Scratch", OverworldPanelIds::kScratchSpace,
         nullptr);
    item(ICON_MD_WIDGETS " Shape Presets", OverworldPanelIds::kShapePresets,
         nullptr);
    item(ICON_MD_ANALYTICS " Usage Statistics", OverworldPanelIds::kUsageStats,
         nullptr);
    const auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*rom);
    if (rom_version == zelda3::OverworldVersion::kVanilla &&
        on_upgrade_rom_version) {
      ImGui::Separator();
      if (ImGui::MenuItem(ICON_MD_UPGRADE
                          " Upgrade to ZSCustomOverworld v3...")) {
        on_upgrade_rom_version(3);
      }
    }
    ImGui::EndPopup();
  }
  if (!overflow) {
    // Inline optional quick controls when horizontal space remains, keeping
    // the 680px laptop toolbar contract intact without collapsing into Tools.
    float post_remaining = right_edge - ImGui::GetItemRectMax().x;
    bool drew_trailing_group = false;
    // Prioritize the zoom readout / 1:1 true-size reset button so it stays
    // visible on medium viewports before optional paint toggles.
    if (get_zoom && on_set_zoom) {
      float zoom_w = 0.0f;
      {
        gui::ScopedTabularFont tabular_font;
        zoom_w = button_width("500%");
      }
      const float needed =
          (drew_trailing_group ? small_gap : GroupSeparatorWidth()) + zoom_w;
      if (post_remaining >= needed) {
        if (!drew_trailing_group) {
          GroupSeparator();
          drew_trailing_group = true;
        } else {
          ImGui::SameLine(0, small_gap);
        }
        DrawZoomReadoutButton();
        post_remaining = right_edge - ImGui::GetItemRectMax().x;
      }
    }
    if (on_toggle_stride_repeat && is_stride_repeat_mode) {
      const float stride_w = button_width(ICON_MD_REPEAT);
      const float needed =
          (drew_trailing_group ? small_gap : GroupSeparatorWidth()) + stride_w;
      if (post_remaining >= needed) {
        if (!drew_trailing_group) {
          GroupSeparator();
          drew_trailing_group = true;
        } else {
          ImGui::SameLine(0, small_gap);
        }
        const bool stride_on = is_stride_repeat_mode();
        if (gui::ToggleButton(ICON_MD_REPEAT, stride_on)) {
          on_toggle_stride_repeat();
        }
        gui::WidgetIdRegistry::Instance().RegisterWidget(
            "OverworldToolbar/toggle:StrideRepeat", "button",
            ImGui::GetItemID());
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              stride_on
                  ? "Brush drag mode: Stride-Repeat (ON)\n"
                    "Multi-tile brushes lock to an axis and repeat at brush "
                    "stride.\nClick to switch back to Free 1-tile drag."
                  : "Brush drag mode: Free (Default)\n"
                    "Click to enable axis-locked Stride-Repeat, or hold "
                    "Shift+drag temporarily.");
        }
      }
    }
  }
  if (overflow) {
    ImGui::EndPopup();
  }
}

}  // namespace yaze::editor
