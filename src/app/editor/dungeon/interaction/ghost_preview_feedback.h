#ifndef YAZE_APP_EDITOR_DUNGEON_INTERACTION_GHOST_PREVIEW_FEEDBACK_H_
#define YAZE_APP_EDITOR_DUNGEON_INTERACTION_GHOST_PREVIEW_FEEDBACK_H_

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"

namespace yaze::editor {

enum class PlacementCapacityState {
  kNormal = 0,
  kNearLimit,
  kAtLimit,
};

inline PlacementCapacityState GetPlacementCapacityState(size_t current_count,
                                                        size_t max_count) {
  if (max_count == 0) {
    return PlacementCapacityState::kNormal;
  }
  if (current_count >= max_count) {
    return PlacementCapacityState::kAtLimit;
  }
  if (current_count + 1 == max_count) {
    return PlacementCapacityState::kNearLimit;
  }
  return PlacementCapacityState::kNormal;
}

inline ImVec4 GetPlacementAccentColor(const gui::Theme& theme,
                                      PlacementCapacityState state,
                                      const ImVec4& normal_color) {
  switch (state) {
    case PlacementCapacityState::kAtLimit:
      return theme.agent.status_error;
    case PlacementCapacityState::kNearLimit:
      return theme.agent.status_warning;
    case PlacementCapacityState::kNormal:
    default:
      return normal_color;
  }
}

inline std::string_view GetPlacementCapacityStatusText(
    PlacementCapacityState state) {
  switch (state) {
    case PlacementCapacityState::kAtLimit:
      return "ROOM FULL";
    case PlacementCapacityState::kNearLimit:
      return "LAST SLOT";
    case PlacementCapacityState::kNormal:
    default:
      return {};
  }
}

inline std::string_view GetPlacementCapacityTooltipSuffix(
    PlacementCapacityState state) {
  switch (state) {
    case PlacementCapacityState::kAtLimit:
      return "Placement blocked";
    case PlacementCapacityState::kNearLimit:
      return "Last available slot";
    case PlacementCapacityState::kNormal:
    default:
      return {};
  }
}

inline void DrawPlacementCapacityBadge(ImDrawList* draw_list,
                                       const ImVec2& badge_min,
                                       const gui::Theme& theme,
                                       PlacementCapacityState state,
                                       std::string_view primary_text) {
  if (state == PlacementCapacityState::kNormal || primary_text.empty()) {
    return;
  }

  const ImVec4 accent =
      GetPlacementAccentColor(theme, state, theme.text_primary);
  const std::string_view status_text = GetPlacementCapacityStatusText(state);
  const ImVec2 primary_size = ImGui::CalcTextSize(primary_text.data());
  const ImVec2 status_size = ImGui::CalcTextSize(status_text.data());
  const float width = std::max(primary_size.x, status_size.x) + 14.0f;
  const float height = primary_size.y + status_size.y + 14.0f;
  const ImVec2 badge_max(badge_min.x + width, badge_min.y + height);

  auto with_alpha = [](ImVec4 c, float a) {
    c.w = a;
    return c;
  };
  draw_list->AddRectFilled(badge_min, badge_max,
                           ImGui::GetColorU32(with_alpha(accent, 0.18f)), 5.0f);
  draw_list->AddRect(badge_min, badge_max,
                     ImGui::GetColorU32(with_alpha(accent, 0.92f)), 5.0f, 2.0f);
  draw_list->AddText(ImVec2(badge_min.x + 7.0f, badge_min.y + 4.0f),
                     ImGui::GetColorU32(theme.text_primary),
                     primary_text.data());
  draw_list->AddText(
      ImVec2(badge_min.x + 7.0f, badge_min.y + 8.0f + primary_size.y),
      ImGui::GetColorU32(with_alpha(accent, 1.0f)), status_text.data());
}

inline ImVec4 GetPlacementSummaryColor(const gui::Theme& theme,
                                       size_t current_count, size_t max_count,
                                       const ImVec4& normal_color) {
  return GetPlacementAccentColor(
      theme, GetPlacementCapacityState(current_count, max_count), normal_color);
}

struct PlacementBadgeRect {
  ImVec2 min{0.0f, 0.0f};
  ImVec2 max{0.0f, 0.0f};
};

inline ImVec2 ClampBadgeOriginToClipRect(ImDrawList* draw_list,
                                         const ImVec2& origin, float width,
                                         float height) {
  if (!draw_list) {
    return origin;
  }
  const ImVec2 clip_min = draw_list->GetClipRectMin();
  const ImVec2 clip_max = draw_list->GetClipRectMax();
  if (clip_max.x <= clip_min.x || clip_max.y <= clip_min.y) {
    return origin;
  }
  constexpr float kMargin = 2.0f;
  const float min_x = clip_min.x + kMargin;
  const float max_x = std::max(min_x, clip_max.x - width - kMargin);
  const float min_y = clip_min.y + kMargin;
  const float max_y = std::max(min_y, clip_max.y - height - kMargin);
  return ImVec2(std::clamp(origin.x, min_x, max_x),
                std::clamp(origin.y, min_y, max_y));
}

// Draws a rounded pill warning badge (e.g. "SHEET NOT LOADED") anchored below a
// ghost preview box. Uses vertical_slot (0 = first row below box, 1 = stacked
// below capacity badge) so capacity and graphics badges never overlap.
inline PlacementBadgeRect DrawPlacementWarningBadge(
    ImDrawList* draw_list, const ImVec2& box_min, const ImVec2& box_max,
    const gui::Theme& theme, std::string_view label, int vertical_slot = 0) {
  if (!draw_list || label.empty()) {
    return {};
  }
  const ImVec2 text_size =
      ImGui::CalcTextSize(label.data(), label.data() + label.size());
  const float pad_x = 6.0f;
  const float pad_y = 3.0f;
  const float width = text_size.x + pad_x * 2.0f;
  const float height = text_size.y + pad_y * 2.0f;
  const float slot_stride = (ImGui::GetTextLineHeight() * 2.0f) + 18.0f;
  const ImVec2 raw_origin(
      box_min.x,
      box_max.y + 6.0f +
          static_cast<float>(std::max(0, vertical_slot)) * slot_stride);
  const ImVec2 badge_min =
      ClampBadgeOriginToClipRect(draw_list, raw_origin, width, height);
  const ImVec2 badge_max(badge_min.x + width, badge_min.y + height);

  ImVec4 border_color = theme.agent.status_warning;
  border_color.w = 0.95f;
  ImVec4 text_color = theme.agent.status_warning;
  text_color.w = 1.0f;
  const ImVec4 fill_color =
      gui::ConvertColorToImVec4(theme.popup_bg.WithAlpha(0.92f));

  draw_list->AddRectFilled(badge_min, badge_max, ImGui::GetColorU32(fill_color),
                           4.0f);
  draw_list->AddRect(badge_min, badge_max, ImGui::GetColorU32(border_color),
                     4.0f, 1.5f);
  draw_list->AddText(ImVec2(badge_min.x + pad_x, badge_min.y + pad_y),
                     ImGui::GetColorU32(text_color), label.data(),
                     label.data() + label.size());
  return PlacementBadgeRect{badge_min, badge_max};
}

// Draws a compact placed-entity warning pill anchored above/below a placed
// 16x16*scale sprite bounds rect, using compact "! GFX" at <1.5x zoom unless
// hovered/selected, and full "SHEET NOT LOADED" at >=1.5x zoom or when
// hovered/selected. Returns the drawn pill screen rect for hover hit-testing.
inline PlacementBadgeRect DrawPlacedSpriteWarningBadge(
    ImDrawList* draw_list, const ImVec2& entity_min, const ImVec2& entity_max,
    const gui::Theme& theme, float canvas_scale, bool force_expanded) {
  if (!draw_list) {
    return {};
  }
  const std::string_view label =
      (force_expanded || canvas_scale >= 1.5f) ? "SHEET NOT LOADED" : "! GFX";
  const ImVec2 text_size =
      ImGui::CalcTextSize(label.data(), label.data() + label.size());
  const float pad_x = 5.0f;
  const float pad_y = 2.0f;
  const float width = text_size.x + pad_x * 2.0f;
  const float height = text_size.y + pad_y * 2.0f;

  const float center_x = (entity_min.x + entity_max.x) * 0.5f;
  float raw_y = entity_min.y - height - 3.0f;
  const ImVec2 clip_min = draw_list->GetClipRectMin();
  const ImVec2 clip_max = draw_list->GetClipRectMax();
  if (clip_max.y > clip_min.y && raw_y < clip_min.y + 2.0f) {
    raw_y = entity_max.y + 3.0f;
  }
  const ImVec2 badge_min = ClampBadgeOriginToClipRect(
      draw_list, ImVec2(center_x - width * 0.5f, raw_y), width, height);
  const ImVec2 badge_max(badge_min.x + width, badge_min.y + height);

  ImVec4 border_color = theme.agent.status_warning;
  border_color.w = 0.95f;
  ImVec4 text_color = theme.agent.status_warning;
  text_color.w = 1.0f;
  const ImVec4 fill_color =
      gui::ConvertColorToImVec4(theme.popup_bg.WithAlpha(0.92f));

  draw_list->AddRectFilled(badge_min, badge_max, ImGui::GetColorU32(fill_color),
                           4.0f);
  draw_list->AddRect(badge_min, badge_max, ImGui::GetColorU32(border_color),
                     4.0f, 1.5f);
  draw_list->AddText(ImVec2(badge_min.x + pad_x, badge_min.y + pad_y),
                     ImGui::GetColorU32(text_color), label.data(),
                     label.data() + label.size());
  return PlacementBadgeRect{badge_min, badge_max};
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_INTERACTION_GHOST_PREVIEW_FEEDBACK_H_
