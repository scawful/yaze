#include "app/gui/widgets/panel_splitter.h"

#include <algorithm>
#include <cmath>

#include "app/gui/core/font_roles.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "imgui/imgui_internal.h"
#include "util/i18n/tr.h"

namespace yaze::gui {

namespace panel_splitter_internal {

float ResolveHitSlop(float visual_thickness, float explicit_hit_slop,
                     bool expanded_touch_target) {
  if (explicit_hit_slop >= 0.0f) {
    return explicit_hit_slop;
  }
  if (!expanded_touch_target) {
    return 0.0f;
  }
  constexpr float kMinTouchSplitterHitThickness = 20.0f;
  const float base = std::max(visual_thickness, 1.0f);
  return std::max(0.0f, (kMinTouchSplitterHitThickness - base) * 0.5f);
}

}  // namespace panel_splitter_internal

namespace {

struct SplitterDragState {
  ImGuiID active_id = 0;
  float start_value = 0.0f;
  float start_mouse_axis = 0.0f;
  bool drag_engaged = false;
  bool cancelled_until_release = false;
};

SplitterDragState& ActiveSplitterDragState() {
  static thread_local SplitterDragState state;
  return state;
}

bool IsExpandedTouchTargetActive() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  if (theme.density_preset == DensityPreset::kComfortable) {
    return true;
  }
  if (ImGui::GetCurrentContext() != nullptr &&
      (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_IsTouchScreen) != 0) {
    return true;
  }
  return false;
}

float ClampSplitterValue(float value, float min_value, float max_value) {
  const float hi = std::max(min_value, max_value);
  return std::clamp(value, min_value, hi);
}

// Registers a splitter layout slot of `visual_size` while expanding its
// interactive hit box symmetrically by `hit_slop_x`/`hit_slop_y` without
// disturbing neighboring layout geometry.
void RunSplitterButton(const char* id, const ImVec2& pos,
                       const ImVec2& visual_size, float hit_slop_x,
                       float hit_slop_y, ImGuiID* out_id,
                       PanelSplitterResult* result) {
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (window == nullptr || window->SkipItems) {
    *out_id = 0;
    return;
  }
  const ImGuiID item_id = window->GetID(id);
  *out_id = item_id;

  const ImRect layout_bb(pos,
                         ImVec2(pos.x + visual_size.x, pos.y + visual_size.y));
  ImGui::ItemSize(visual_size);
  const ImRect hit_bb(
      ImVec2(layout_bb.Min.x - hit_slop_x, layout_bb.Min.y - hit_slop_y),
      ImVec2(layout_bb.Max.x + hit_slop_x, layout_bb.Max.y + hit_slop_y));
  if (!ImGui::ItemAdd(hit_bb, item_id)) {
    return;
  }
  bool hovered = false;
  bool held = false;
  ImGui::ButtonBehavior(hit_bb, item_id, &hovered, &held);
  result->hovered = hovered;
  result->active = held || ImGui::IsItemActive();
  result->deactivated = ImGui::IsItemDeactivated();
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
  const float hit_slop = panel_splitter_internal::ResolveHitSlop(
      splitter_width, options.hit_slop, IsExpandedTouchTargetActive());

  ImGuiID item_id = 0;
  RunSplitterButton(id, splitter_pos, ImVec2(splitter_width, safe_height),
                    hit_slop, 0.0f, &item_id, &result);

  if (result.hovered || result.active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
  }

  SplitterDragState& drag = ActiveSplitterDragState();
  if (result.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    result.reset_requested = true;
    if (options.reset_value.has_value()) {
      *size = ClampSplitterValue(*options.reset_value, min_size, max_size);
    } else {
      *size = ClampSplitterValue(*size, min_size, max_size);
    }
    if (drag.active_id == item_id) {
      drag = SplitterDragState{};
    }
  }

  const float mouse_x = ImGui::GetIO().MousePos.x;
  if (result.active && item_id != 0) {
    if (drag.active_id != item_id) {
      drag.active_id = item_id;
      drag.start_value = *size;
      drag.start_mouse_axis = mouse_x;
      drag.drag_engaged = (options.drag_deadband <= 0.0f);
      drag.cancelled_until_release = false;
    }

    if (drag.cancelled_until_release) {
      *size = drag.start_value;
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      *size = drag.start_value;
      drag.drag_engaged = false;
      drag.cancelled_until_release = true;
      result.cancelled = true;
      ImGui::ClearActiveID();
    } else {
      const float total_delta = mouse_x - drag.start_mouse_axis;
      if (!drag.drag_engaged &&
          std::fabs(total_delta) >= options.drag_deadband) {
        drag.drag_engaged = true;
      }
      if (drag.drag_engaged) {
        result.dragging = true;
        const float proposed = options.invert_delta
                                   ? (drag.start_value - total_delta)
                                   : (drag.start_value + total_delta);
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
            ScopedTabularFont tabular_font;
            ImGui::SetTooltip(tr("Width: %.0f px (Esc to cancel)"), *size);
          }
        }
      }
    }
  } else if (drag.active_id == item_id && item_id != 0) {
    drag = SplitterDragState{};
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

namespace panel_splitter_internal {

void ResetDragStateForTest() {
  ActiveSplitterDragState() = SplitterDragState{};
}

}  // namespace panel_splitter_internal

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
  const float hit_slop = panel_splitter_internal::ResolveHitSlop(
      splitter_height, options.hit_slop, IsExpandedTouchTargetActive());

  ImGuiID item_id = 0;
  RunSplitterButton(id, splitter_pos, ImVec2(splitter_width, splitter_height),
                    0.0f, hit_slop, &item_id, &result);

  if (result.hovered || result.active) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  }
  if (result.hovered && options.tooltip != nullptr &&
      options.tooltip[0] != '\0') {
    ImGui::SetTooltip("%s", tr(options.tooltip));
  }

  SplitterDragState& drag = ActiveSplitterDragState();
  const float mouse_y = ImGui::GetIO().MousePos.y;
  if (result.active && item_id != 0) {
    if (drag.active_id != item_id) {
      drag.active_id = item_id;
      drag.start_value = *value;
      drag.start_mouse_axis = mouse_y;
      drag.drag_engaged = (options.drag_deadband <= 0.0f);
      drag.cancelled_until_release = false;
    }

    if (drag.cancelled_until_release) {
      *value = drag.start_value;
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      *value = drag.start_value;
      drag.drag_engaged = false;
      drag.cancelled_until_release = true;
      result.cancelled = true;
      ImGui::ClearActiveID();
    } else {
      const float total_delta = mouse_y - drag.start_mouse_axis;
      if (!drag.drag_engaged &&
          std::fabs(total_delta) >= options.drag_deadband) {
        drag.drag_engaged = true;
      }
      if (drag.drag_engaged) {
        result.dragging = true;
        const float signed_delta =
            (options.invert_delta ? -total_delta : total_delta) * delta_scale;
        *value = ClampSplitterValue(drag.start_value + signed_delta, min_value,
                                    max_value);
      }
    }
  } else if (drag.active_id == item_id && item_id != 0) {
    drag = SplitterDragState{};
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
