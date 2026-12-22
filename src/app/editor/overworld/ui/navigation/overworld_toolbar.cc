#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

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

constexpr const char* kUnifiedWorldLabels[] = {"LW", "DW", "SW"};
constexpr const char* kUnifiedWorldTips[] = {
    "Light World\nLeft-click: show/hide • Right-click: scroll to world",
    "Dark World (Eon Abyss)\nLeft-click: show/hide • Right-click: scroll to "
    "world",
    "Special World ($80-$BF)\nLeft-click: show/hide • "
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
    return "Story preview unavailable on Special World ($A0-$BF) maps.\n"
           "Switch to a ROM overworld map to preview story states.";
  }
  if (control_id == "Insert Item" && project_terrain) {
    return "Insert Item unavailable on Special World ($A0-$BF) maps.\n"
           "These maps store tiles separately from ROM item tables.";
  }
  if (control_id == "Annotate" && !can_annotate_flag) {
    return "Annotate unavailable: open or bind a project to save map review "
           "notes.";
  }
  if (control_id == "Entities" && project_terrain) {
    return "Entity tools unavailable on Special World ($A0-$BF) maps.\n"
           "Switch to a ROM overworld map to edit entrances, exits, items, or "
           "sprites.";
  }
  if (control_id == "Items" && is_tail_map) {
    return "Items unavailable on Special World ($A0-$BF) maps "
           "(SRAM event storage unallocated)";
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

void OverworldToolbar::Draw(int& current_world, int& current_map,
                            bool& current_map_lock, EditingMode& current_mode,
                            EntityEditMode& /*entity_edit_mode*/,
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

  const auto& layout = CurrentOverworldLayout().toolbar;
  gui::StyleVarGuard toolbar_style_guard(
      {{ImGuiStyleVar_FramePadding, gui::ScaledSize(layout.padding, 3.0f)},
       {ImGuiStyleVar_ItemSpacing, gui::ScaledSize(4.0f, 4.0f)}});
  gui::IdScope toolbar_id("OverworldToolbar");

  // --- World -----------------------------------------------------------------
  const OverworldCanvasLayoutMode layout_mode =
      get_layout_mode ? get_layout_mode()
                      : OverworldCanvasLayoutMode::kSingleWorld;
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
    const bool bg = bg_active && bg_active();
    if (can_open_bg && can_open_bg()) {
      if (gui::ToggleButton("BG", bg) && !bg && on_open_bg)
        on_open_bg();
      gui::WidgetIdRegistry::Instance().RegisterWidget(
          "OverworldToolbar/world:bg", "button", ImGui::GetItemID());
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Subscreen overlay maps");
      ImGui::SameLine();
    }
    if (gui::ToggleButton("Minish", editing_minish && !bg) &&
        (!editing_minish || bg) && on_open_minish)
      on_open_minish();
    gui::WidgetIdRegistry::Instance().RegisterWidget(
        "OverworldToolbar/world:minish", "button", ImGui::GetItemID());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Minish World project terrain");
    if ((editing_minish || (minish_active && minish_active())) &&
        !(bg_active && bg_active()))
      return;
  }

  const bool subscreens = bg_active && bg_active();
  if (!subscreens) {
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
            "Special World ($A0-$BF) • Entity Limits:\n"
            "• Items: Disabled (SRAM event storage $7EF000-$7EF4FF "
            "unallocated)\n"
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

    // Map properties use the same edit callbacks as the sidebar.
    {
      gui::DisabledScope story_disabled(project_terrain);
      ImGui::SameLine(0, gui::ScaledPx(4.0f));
      const bool phased =
          overworld->resolved_layout().lyra_layout.revision == 5;
      const std::string story_label =
          phased ? kOracleSpritePhases[std::clamp(game_state, 0, 2)]
                 : absl::StrFormat("Story %d", game_state);
      ImGui::SetNextItemWidth(ImGui::CalcTextSize(story_label.c_str()).x +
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
          const std::string label = absl::StrFormat(
              "%d — %s", state,
              phased ? kOracleSpritePhases[state] : kGameStateNames[state]);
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
  }
  // Secondary actions already live in the Overworld menu. Draw one set of
  // tools, in the user's order, regardless of available dock width.
  const auto button_width = [](const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x +
           ImGui::GetStyle().FramePadding.x * 2.0f;
  };
  const float small_gap = gui::ScaledPx(layout.gap);
  const float remaining = right_edge - ImGui::GetItemRectMax().x;
  const auto group_width = [&](bool text) {
    if (subscreens)
      return GroupSeparatorWidth() +
             button_width(text ? "Select" : ICON_MD_MOUSE) +
             button_width(text ? "Paint" : ICON_MD_DRAW) +
             button_width(text ? "Fill" : ICON_MD_FORMAT_COLOR_FILL) +
             2 * small_gap;
    return GroupSeparatorWidth() +
           button_width(text ? "Select" : ICON_MD_MOUSE) +
           button_width(text ? "Paint" : ICON_MD_DRAW) +
           button_width(text ? "Fill" : ICON_MD_FORMAT_COLOR_FILL) +
           button_width(text ? "Insert" : ICON_MD_GRASS) + 3 * small_gap +
           (on_toggle_annotate
                ? small_gap +
                      button_width(text ? "Annotate" : ICON_MD_EDIT_NOTE)
                : 0.f);
  };
  const bool use_text = layout.text && group_width(true) <= remaining;
  const char* select_label = use_text ? "Select" : ICON_MD_MOUSE;
  const char* paint_label = use_text ? "Paint" : ICON_MD_DRAW;
  const char* fill_label = use_text ? "Fill" : ICON_MD_FORMAT_COLOR_FILL;
  const char* insert_label = use_text ? "Insert" : ICON_MD_GRASS;
  const char* annotate_label = use_text ? "Annotate" : ICON_MD_EDIT_NOTE;
  const auto set_mode = [&](EditingMode mode) {
    if (on_set_mode) {
      on_set_mode(mode);
    } else {
      current_mode = mode;
    }
  };
  const std::string brush_tip = WithHint(
      "Brush (2)\nLeft-drag: free 1-tile paint   Shift+left-drag: axis-locked "
      "stride repeat\n"
      "Right-click: sample tile16 (or I)   Right-drag: capture a brush\n"
      "[ / ]: previous / next tile16   Shift+Right-click: map menu",
      "overworld.brush_toggle");
  const std::string fill_tip = WithHint(
      "Fill screen\nClick fills the 32x32 screen under the cursor\n"
      "Right-click: sample tile16   Shift+Right-click: map menu",
      "overworld.fill");
  const std::string insert_tip =
      project_terrain
          ? DisabledControlReason("Insert Item", /*project_terrain=*/true,
                                  /*can_annotate_flag=*/true,
                                  /*is_tail_map=*/false)
          : std::string(
                "Insert Item\nPick an item from the list, then click the map "
                "to place it");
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

  {
    if (group_width(use_text) <= remaining)
      GroupSeparator();
    bool first = true;
    for (const auto& tool : layout.tools) {
      if (subscreens && (tool == "insert" || tool == "annotate"))
        continue;
      if (tool == "annotate" && !on_toggle_annotate)
        continue;
      if (!first)
        ImGui::SameLine(0, small_gap);
      first = false;
      if (tool == "select") {
        if (ToolButton(
                select_label,
                subscreens
                    ? "Select (1)\nLeft-drag or middle-drag to pan"
                    : "Select (1)\nLeft-drag empty map: pan   Middle-drag: "
                      "pan\n"
                      "Drag entities to move them   Right-click: map menu\n"
                      "Double-click a map: Map Properties",
                current_mode == EditingMode::MOUSE, "Select")) {
          set_mode(EditingMode::MOUSE);
        }
      } else if (tool == "paint") {
        if (ToolButton(paint_label, brush_tip.c_str(),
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
      } else if (tool == "fill") {
        if (ToolButton(fill_label, fill_tip.c_str(),
                       current_mode == EditingMode::FILL_TILE, "Fill")) {
          set_mode(EditingMode::FILL_TILE);
        }
      } else if (tool == "insert") {
        gui::DisabledScope insert_disabled(project_terrain);
        if (ToolButton(insert_label, insert_tip.c_str(), false,
                       "Insert Item")) {
          if (on_insert_item) {
            on_insert_item();
          }
        }
      } else if (on_toggle_annotate) {
        gui::DisabledScope annotate_disabled(!annotate_allowed);
        if (ToolButton(annotate_label, annotate_tip.c_str(),
                       is_annotating && is_annotating(), "Annotate")) {
          on_toggle_annotate();
        }
      }
    }
    if (layout.zoom && get_zoom && on_set_zoom) {
      float zoom_w = 0.0f;
      {
        gui::ScopedTabularFont tabular_font;
        zoom_w = button_width("500%");
      }
      const float post_remaining = right_edge - ImGui::GetItemRectMax().x;
      if (post_remaining >= GroupSeparatorWidth() + zoom_w) {
        GroupSeparator();
        DrawZoomReadoutButton();
      }
    }
  }
}

}  // namespace yaze::editor
