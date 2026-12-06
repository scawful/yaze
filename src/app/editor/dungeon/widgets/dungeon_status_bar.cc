#include "dungeon_status_bar.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cstdio>

#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_selection_snapshot.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"

namespace yaze::editor {

namespace {

float CalcStatusIconButtonWidth(const char* icon, float button_height) {
  if (!icon || !*icon) {
    return button_height;
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const float glyph_width = ImGui::CalcTextSize(icon).x;
  const float extra = std::max(2.0f, style.FramePadding.x);
  return std::max(
      button_height,
      std::ceil(glyph_width + (style.FramePadding.x * 2.0f) + extra));
}

}  // namespace

void DungeonStatusBar::Draw(const DungeonStatusBarState& state) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // Reserve a fixed-height bar at the bottom, respecting UIConfig minimum
  const float font_bar =
      ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f;
  const float bar_height =
      std::max(font_bar, gui::ScaledPx(gui::UIConfig::kStatusBarHeight));

  gui::StyleColorGuard bar_colors({
      {ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.frame_bg)},
  });

  ImGui::BeginChild(
      "##DungeonStatusBar", ImVec2(-1, bar_height), ImGuiChildFlags_None,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float tight_gap = gui::ScaledPx(4.0f);

  // Tool mode indicator
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled(ICON_MD_BUILD);
  ImGui::SameLine(0, tight_gap);
  ImGui::Text("%s", state.tool_mode);
  if (state.workflow_mode != nullptr && state.workflow_mode[0] != '\0') {
    ImGui::SameLine(0, spacing);
    ImGui::TextDisabled("|");
    ImGui::SameLine(0, spacing);
    const ImVec4 workflow_color =
        state.workflow_primary ? gui::ConvertColorToImVec4(theme.success)
                               : gui::ConvertColorToImVec4(theme.warning);
    ImGui::TextColored(workflow_color, "%s %s", ICON_MD_WORKSPACES,
                       state.workflow_mode);
  }
  ImGui::SameLine(0, spacing * 2);

  // Separator
  ImGui::TextDisabled("|");
  ImGui::SameLine(0, spacing * 2);

  // Undo/Redo buttons with depth indicator
  {
    const float button_height =
        std::max(gui::IconSize::Small().y + tight_gap, bar_height - tight_gap);
    const ImVec2 undo_size(
        CalcStatusIconButtonWidth(ICON_MD_UNDO, button_height), button_height);
    const ImVec2 redo_size(
        CalcStatusIconButtonWidth(ICON_MD_REDO, button_height), button_height);

    {
      gui::DisabledScope disabled(!state.can_undo);

      // Build tooltip string for undo
      char undo_tip[128];
      snprintf(undo_tip, sizeof(undo_tip), "Undo%s%s",
               state.undo_desc ? ": " : "",
               state.undo_desc ? state.undo_desc : "");
      if (gui::ThemedIconButton(
              ICON_MD_UNDO, state.can_undo ? undo_tip : nullptr, undo_size)) {
        if (state.on_undo)
          state.on_undo();
      }
      if (!state.can_undo &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tr("Nothing to undo"));
      }
    }
    ImGui::SameLine(0, tight_gap);

    {
      gui::DisabledScope disabled(!state.can_redo);

      // Build tooltip string for redo
      char redo_tip[128];
      snprintf(redo_tip, sizeof(redo_tip), "Redo%s%s",
               state.redo_desc ? ": " : "",
               state.redo_desc ? state.redo_desc : "");
      if (gui::ThemedIconButton(
              ICON_MD_REDO, state.can_redo ? redo_tip : nullptr, redo_size)) {
        if (state.on_redo)
          state.on_redo();
      }
      if (!state.can_redo &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tr("Nothing to redo"));
      }
    }

    if (state.undo_depth > 0) {
      ImGui::SameLine(0, tight_gap);
      gui::ScopedTabularFont tabular_font;
      ImGui::TextDisabled("(%d)", state.undo_depth);
    }
  }
  ImGui::SameLine(0, spacing * 2);

  // Separator
  ImGui::TextDisabled("|");
  ImGui::SameLine(0, spacing * 2);

  // Selection summary
  if (state.selection_count > 0) {
    ImGui::TextDisabled(ICON_MD_SELECT_ALL);
    ImGui::SameLine(0, tight_gap);
    ImGui::Text("%s", state.selection_summary.c_str());
  } else {
    ImGui::TextDisabled("%s", state.selection_summary.c_str());
  }
  if (state.selection_count > 0 && state.on_selection) {
    if (ImGui::IsItemHovered()) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::SetTooltip(tr("Open Selection inspector"));
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
      state.on_selection();
    }
  }
  ImGui::SameLine(0, spacing * 2);

  // Separator
  ImGui::TextDisabled("|");
  ImGui::SameLine(0, spacing * 2);

  // Zoom level
  ImGui::TextDisabled(ICON_MD_ZOOM_IN);
  ImGui::SameLine(0, tight_gap);
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text("%d%%", state.zoom_percent);
  }
  // Right-aligned section: dirty indicator + compact room ID
  {
    gui::ScopedTabularFont tabular_font;
    char right_text[64];
    if (state.room_id >= 0) {
      if (state.room_dirty) {
        snprintf(right_text, sizeof(right_text),
                 ICON_MD_CIRCLE " Unsaved 0x%03X", state.room_id);
      } else {
        snprintf(right_text, sizeof(right_text), "0x%03X", state.room_id);
      }
    } else {
      snprintf(right_text, sizeof(right_text), "No room");
    }

    const float text_width = ImGui::CalcTextSize(right_text).x;
    const float right_x = ImGui::GetWindowWidth() - text_width -
                          ImGui::GetStyle().WindowPadding.x;

    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right_x));

    if (state.room_dirty) {
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning), "%s",
                         right_text);
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            tr("Room has pending editor changes. Apply Room writes them to the "
               "loaded ROM buffer."));
      }
    } else {
      ImGui::TextDisabled("%s", right_text);
    }
  }

  ImGui::EndChild();
}

DungeonStatusBarState DungeonStatusBar::BuildState(
    const DungeonCanvasViewer& viewer, const char* tool_mode, bool room_dirty) {
  DungeonStatusBarState state;
  state.tool_mode = tool_mode;
  state.room_dirty = room_dirty;
  state.room_id = viewer.current_room_id();

  // Zoom from canvas
  float scale = viewer.canvas().GetGlobalScale();
  state.zoom_percent = static_cast<int>(scale * 100.0f + 0.5f);

  // Selection from object interaction
  const auto& interaction =
      const_cast<DungeonCanvasViewer&>(viewer).object_interaction();
  const auto snapshot = BuildDungeonSelectionSnapshot(
      interaction, viewer.rooms(), viewer.current_room_id());
  state.selection_count = static_cast<int>(snapshot.count);
  state.selection_layer = snapshot.selection_layer;
  state.selection_summary = GetDungeonSelectionSummaryText(snapshot);

  return state;
}

}  // namespace yaze::editor
