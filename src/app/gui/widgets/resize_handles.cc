#include "app/gui/widgets/resize_handles.h"

#include <algorithm>
#include <cmath>

#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace resize_handles_internal {

float SnapCoord(float v, float snap) {
  if (snap <= 0.0f)
    return v;
  return std::round(v / snap) * snap;
}

HandleZone HitTestZone(ImVec2 mouse, const ImRect& rect, HandleMask mask,
                       float handle_size) {
  const float s = handle_size;
  const float half = s * 0.5f;
  const ImVec2 mn = rect.Min;
  const ImVec2 mx = rect.Max;

  auto contains = [&](float x0, float y0, float x1, float y1) {
    return mouse.x >= x0 && mouse.x <= x1 && mouse.y >= y0 && mouse.y <= y1;
  };

  // Corner hit-tests first (priority over edges).
  if (Has(mask, HandleMask::kNW) &&
      contains(mn.x - half, mn.y - half, mn.x + half, mn.y + half)) {
    return HandleZone::kNW;
  }
  if (Has(mask, HandleMask::kNE) &&
      contains(mx.x - half, mn.y - half, mx.x + half, mn.y + half)) {
    return HandleZone::kNE;
  }
  if (Has(mask, HandleMask::kSW) &&
      contains(mn.x - half, mx.y - half, mn.x + half, mx.y + half)) {
    return HandleZone::kSW;
  }
  if (Has(mask, HandleMask::kSE) &&
      contains(mx.x - half, mx.y - half, mx.x + half, mx.y + half)) {
    return HandleZone::kSE;
  }

  // Edge strips (inset from corners).
  if (Has(mask, HandleMask::kN) &&
      contains(mn.x + half, mn.y - half, mx.x - half, mn.y + half)) {
    return HandleZone::kN;
  }
  if (Has(mask, HandleMask::kS) &&
      contains(mn.x + half, mx.y - half, mx.x - half, mx.y + half)) {
    return HandleZone::kS;
  }
  if (Has(mask, HandleMask::kW) &&
      contains(mn.x - half, mn.y + half, mn.x + half, mx.y - half)) {
    return HandleZone::kW;
  }
  if (Has(mask, HandleMask::kE) &&
      contains(mx.x - half, mn.y + half, mx.x + half, mx.y - half)) {
    return HandleZone::kE;
  }

  return HandleZone::kNone;
}

void ApplyDragDelta(ImRect* rect, HandleZone zone, ImVec2 delta, float snap,
                    float min_width, float min_height) {
  if (!rect || zone == HandleZone::kNone)
    return;

  const bool move_min_x = zone == HandleZone::kNW || zone == HandleZone::kW ||
                          zone == HandleZone::kSW;
  const bool move_max_x = zone == HandleZone::kNE || zone == HandleZone::kE ||
                          zone == HandleZone::kSE;
  const bool move_min_y = zone == HandleZone::kNW || zone == HandleZone::kN ||
                          zone == HandleZone::kNE;
  const bool move_max_y = zone == HandleZone::kSW || zone == HandleZone::kS ||
                          zone == HandleZone::kSE;

  if (move_min_x)
    rect->Min.x = SnapCoord(rect->Min.x + delta.x, snap);
  if (move_max_x)
    rect->Max.x = SnapCoord(rect->Max.x + delta.x, snap);
  if (move_min_y)
    rect->Min.y = SnapCoord(rect->Min.y + delta.y, snap);
  if (move_max_y)
    rect->Max.y = SnapCoord(rect->Max.y + delta.y, snap);

  // Enforce minimum size by pushing the dragged side, not the anchor side.
  if (move_min_x && rect->Max.x - rect->Min.x < min_width)
    rect->Min.x = rect->Max.x - min_width;
  if (move_max_x && rect->Max.x - rect->Min.x < min_width)
    rect->Max.x = rect->Min.x + min_width;
  if (move_min_y && rect->Max.y - rect->Min.y < min_height)
    rect->Min.y = rect->Max.y - min_height;
  if (move_max_y && rect->Max.y - rect->Min.y < min_height)
    rect->Max.y = rect->Min.y + min_height;
}

float ResolveHitTestSize(float visual_size, float explicit_hit_slop,
                         bool expanded_touch_target) {
  const float base = std::max(visual_size, 1.0f);
  if (explicit_hit_slop >= 0.0f) {
    return base + explicit_hit_slop * 2.0f;
  }
  if (expanded_touch_target) {
    constexpr float kMinTouchHandleHitSize = 24.0f;
    return std::max(base, kMinTouchHandleHitSize);
  }
  return base;
}

bool ExceedsDragDeadband(ImVec2 start_pos, ImVec2 current_pos,
                         float deadband_px) {
  if (deadband_px <= 0.0f) {
    return true;
  }
  const float dx = current_pos.x - start_pos.x;
  const float dy = current_pos.y - start_pos.y;
  return (dx * dx + dy * dy) >= (deadband_px * deadband_px);
}

ImVec4 GetDefaultHandleColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.selection_handle);
}

}  // namespace resize_handles_internal

namespace {

struct ResizeDragState {
  HandleZone active_zone = HandleZone::kNone;
  ImGuiID active_id = 0;
  ImVec2 start_mouse = ImVec2(0.0f, 0.0f);
  ImRect start_rect;
  bool drag_engaged = false;
  bool cancelled_until_release = false;
};

ResizeDragState& ActiveResizeDragState() {
  static thread_local ResizeDragState state;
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

ImGuiMouseCursor CursorForZone(HandleZone zone) {
  switch (zone) {
    case HandleZone::kN:
    case HandleZone::kS:
      return ImGuiMouseCursor_ResizeNS;
    case HandleZone::kW:
    case HandleZone::kE:
      return ImGuiMouseCursor_ResizeEW;
    case HandleZone::kNE:
    case HandleZone::kSW:
      return ImGuiMouseCursor_ResizeNESW;
    case HandleZone::kNW:
    case HandleZone::kSE:
      return ImGuiMouseCursor_ResizeNWSE;
    default:
      return ImGuiMouseCursor_Arrow;
  }
}

ImRect HandleRect(HandleZone zone, const ImRect& rect, float handle_size) {
  const float half = handle_size * 0.5f;
  const ImVec2 mn = rect.Min;
  const ImVec2 mx = rect.Max;
  switch (zone) {
    case HandleZone::kNW:
      return ImRect(mn.x - half, mn.y - half, mn.x + half, mn.y + half);
    case HandleZone::kNE:
      return ImRect(mx.x - half, mn.y - half, mx.x + half, mn.y + half);
    case HandleZone::kSW:
      return ImRect(mn.x - half, mx.y - half, mn.x + half, mx.y + half);
    case HandleZone::kSE:
      return ImRect(mx.x - half, mx.y - half, mx.x + half, mx.y + half);
    case HandleZone::kN:
      return ImRect(mn.x + half, mn.y - half, mx.x - half, mn.y + half);
    case HandleZone::kS:
      return ImRect(mn.x + half, mx.y - half, mx.x - half, mx.y + half);
    case HandleZone::kW:
      return ImRect(mn.x - half, mn.y + half, mn.x + half, mx.y - half);
    case HandleZone::kE:
      return ImRect(mx.x - half, mn.y + half, mx.x + half, mx.y - half);
    default:
      return ImRect();
  }
}

}  // namespace

namespace resize_handles_internal {

void ResetDragStateForTest() {
  ActiveResizeDragState() = ResizeDragState{};
}

}  // namespace resize_handles_internal

bool ResizeHandles(ImRect* rect, HandleMask mask, float snap, ImGuiID id,
                   const ResizeHandleStyle& style) {
  if (!rect)
    return false;

  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr)
    return false;

  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (window == nullptr || window->SkipItems)
    return false;

  if (id == 0) {
    id = window->GetID(rect);
  }

  const float hit_size = resize_handles_internal::ResolveHitTestSize(
      style.handle_size, style.hit_slop, IsExpandedTouchTargetActive());
  const ImVec2 mouse = ImGui::GetMousePos();
  const HandleZone hovered_zone =
      resize_handles_internal::HitTestZone(mouse, *rect, mask, hit_size);

  ResizeDragState& drag = ActiveResizeDragState();
  bool committed = false;

  if (drag.active_id == id && drag.active_zone != HandleZone::kNone) {
    if (drag.cancelled_until_release) {
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        drag = ResizeDragState{};
      }
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      // Cancel active resize and restore pre-drag rect cleanly.
      *rect = drag.start_rect;
      drag.drag_engaged = false;
      drag.cancelled_until_release = true;
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        drag = ResizeDragState{};
      }
    } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (!drag.drag_engaged &&
          resize_handles_internal::ExceedsDragDeadband(drag.start_mouse, mouse,
                                                       style.drag_deadband)) {
        drag.drag_engaged = true;
      }
      if (drag.drag_engaged) {
        const ImVec2 total_delta(mouse.x - drag.start_mouse.x,
                                 mouse.y - drag.start_mouse.y);
        ImRect next_rect = drag.start_rect;
        resize_handles_internal::ApplyDragDelta(
            &next_rect, drag.active_zone, total_delta, snap, style.min_width,
            style.min_height);
        *rect = next_rect;
      }
      ImGui::SetMouseCursor(CursorForZone(drag.active_zone));
    } else {
      // Mouse released — commit only if the pointer crossed the drag deadband.
      committed = drag.drag_engaged;
      drag = ResizeDragState{};
    }
  } else if (hovered_zone != HandleZone::kNone &&
             ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    drag.active_id = id;
    drag.active_zone = hovered_zone;
    drag.start_mouse = mouse;
    drag.start_rect = *rect;
    drag.drag_engaged = (style.drag_deadband <= 0.0f);
    drag.cancelled_until_release = false;
    ImGui::SetMouseCursor(CursorForZone(hovered_zone));
  } else if (hovered_zone != HandleZone::kNone) {
    ImGui::SetMouseCursor(CursorForZone(hovered_zone));
  }

  // Draw handles.
  ImVec4 color = style.color;
  if (color.w == 0.0f) {
    color = resize_handles_internal::GetDefaultHandleColor();
  }
  const ImU32 color_u32 = ImGui::ColorConvertFloat4ToU32(color);

  ImDrawList* draw_list = window->DrawList;
  static constexpr HandleZone kAllZones[] = {
      HandleZone::kNW, HandleZone::kN,  HandleZone::kNE, HandleZone::kW,
      HandleZone::kE,  HandleZone::kSW, HandleZone::kS,  HandleZone::kSE,
  };
  static constexpr HandleMask kZoneMask[] = {
      HandleMask::kNW, HandleMask::kN,  HandleMask::kNE, HandleMask::kW,
      HandleMask::kE,  HandleMask::kSW, HandleMask::kS,  HandleMask::kSE,
  };
  for (std::size_t i = 0; i < 8; ++i) {
    if (!Has(mask, kZoneMask[i]))
      continue;
    const ImRect r = HandleRect(kAllZones[i], *rect, style.handle_size);
    draw_list->AddRectFilled(r.Min, r.Max, color_u32);
  }

  return committed;
}

}  // namespace gui
}  // namespace yaze
