#include "app/gui/widgets/panel_splitter.h"

#include <algorithm>
#include <cmath>

#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "util/i18n/tr.h"

namespace yaze::gui {

namespace {

float ClampSplitterValue(float value, float min_value, float max_value) {
  const float hi = std::max(min_value, max_value);
  return std::clamp(value, min_value, hi);
}

PanelSplitterResult DrawVerticalSplitterImpl(
    const char* id, float height, float* size, float min_size, float max_size,
    const VerticalPanelSplitterOptions& options) {
  PanelSplitterResult result;
  if (!size) {
    return result;
  }

  const float splitter_width =
      options.width > 0.0f ? options.width : UIConfig::kSplitterWidth;
  const float safe_height = std::max(height, 1.0f);
  const ImVec2 splitter_pos = ImGui::GetCursorScreenPos();

  ImGui::InvisibleButton(id, ImVec2(splitter_width, safe_height));
  result.hovered = ImGui::IsItemHovered();
  result.active = ImGui::IsItemActive();
  result.deactivated = ImGui::IsItemDeactivated();

  if (result.hovered || result.active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }

  if (result.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    result.reset_requested = true;
    if (options.reset_value.has_value()) {
      *size = ClampSplitterValue(*options.reset_value, min_size, max_size);
    } else {
      *size = ClampSplitterValue(*size, min_size, max_size);
    }
  }

  if (result.active) {
    const float delta = ImGui::GetIO().MouseDelta.x;
    if (std::fabs(delta) > 0.0f) {
      result.dragging = true;
    }
    const float proposed =
        options.invert_delta ? (*size - delta) : (*size + delta);
    if (options.collapse_threshold.has_value() &&
        proposed < *options.collapse_threshold) {
      result.collapse_requested = true;
      *size = ClampSplitterValue(min_size, min_size, max_size);
      if (options.collapse_tooltip != nullptr) {
        ImGui::SetTooltip("%s", tr(options.collapse_tooltip));
      }
    } else {
      *size = ClampSplitterValue(proposed, min_size, max_size);
      if (options.show_width_tooltip) {
        ImGui::SetTooltip(tr("Width: %.0f px"), *size);
      }
    }
  }

  ImVec4 splitter_color = GetOutlineVec4();
  splitter_color.w = result.active ? 0.95f : (result.hovered ? 0.72f : 0.35f);
  const float line_x = options.draw_line_at_edge
                           ? (splitter_pos.x + options.edge_line_x_offset)
                           : (splitter_pos.x + splitter_width * 0.5f);
  ImGui::GetWindowDrawList()->AddLine(
      ImVec2(line_x, splitter_pos.y),
      ImVec2(line_x, splitter_pos.y + safe_height),
      ImGui::GetColorU32(splitter_color), result.active ? 2.0f : 1.0f);

  return result;
}

}  // namespace

PanelSplitterResult DrawVerticalPanelSplitter(
    const char* id, float height, float* size, float min_size, float max_size,
    const VerticalPanelSplitterOptions& options) {
  return DrawVerticalSplitterImpl(id, height, size, min_size, max_size,
                                  options);
}

PanelSplitterResult DrawVerticalPanelSplitterAt(
    const char* id, const ImVec2& screen_pos, float height, float* size,
    float min_size, float max_size,
    const VerticalPanelSplitterOptions& options) {
  const ImVec2 prev_cursor = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(screen_pos);
  const PanelSplitterResult result =
      DrawVerticalSplitterImpl(id, height, size, min_size, max_size, options);
  if (options.restore_cursor) {
    ImGui::SetCursorScreenPos(prev_cursor);
  }
  return result;
}

PanelSplitterResult DrawHorizontalPanelSplitter(
    const char* id, float* value, float min_value, float max_value,
    float delta_scale, const HorizontalPanelSplitterOptions& options) {
  PanelSplitterResult result;
  if (!value) {
    return result;
  }

  const float splitter_height =
      options.height > 0.0f ? options.height : UIConfig::kSplitterWidth;
  const float splitter_width =
      options.width > 0.0f ? options.width
                           : std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const ImVec2 splitter_pos = ImGui::GetCursorScreenPos();

  ImGui::InvisibleButton(id, ImVec2(splitter_width, splitter_height));
  result.hovered = ImGui::IsItemHovered();
  result.active = ImGui::IsItemActive();
  result.deactivated = ImGui::IsItemDeactivated();

  if (result.hovered || result.active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  }
  if (result.hovered && options.tooltip != nullptr &&
      options.tooltip[0] != '\0') {
    ImGui::SetTooltip("%s", tr(options.tooltip));
  }
  if (result.active) {
    const float delta_y = ImGui::GetIO().MouseDelta.y;
    if (std::fabs(delta_y) > 0.0f) {
      result.dragging = true;
    }
    const float signed_delta =
        (options.invert_delta ? -delta_y : delta_y) * delta_scale;
    *value = ClampSplitterValue(*value + signed_delta, min_value, max_value);
  }

  if (options.draw_line) {
    ImVec4 splitter_color = GetOutlineVec4();
    splitter_color.w = result.active ? 0.95f : (result.hovered ? 0.72f : 0.35f);
    const float line_y = splitter_pos.y + splitter_height * 0.5f;
    ImGui::GetWindowDrawList()->AddLine(
        ImVec2(splitter_pos.x, line_y),
        ImVec2(splitter_pos.x + splitter_width, line_y),
        ImGui::GetColorU32(splitter_color), result.active ? 2.0f : 1.0f);
  }

  return result;
}

}  // namespace yaze::gui
