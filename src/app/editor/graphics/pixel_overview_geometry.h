#ifndef YAZE_APP_EDITOR_GRAPHICS_PIXEL_OVERVIEW_GEOMETRY_H_
#define YAZE_APP_EDITOR_GRAPHICS_PIXEL_OVERVIEW_GEOMETRY_H_

#include <algorithm>
#include <cmath>
#include <optional>

#include "imgui/imgui.h"

namespace yaze::editor {

struct PixelOverviewViewport {
  ImVec2 min;
  ImVec2 max;
};

// Convert the visible canvas clip to sheet-pixel coordinates.
inline std::optional<PixelOverviewViewport> PixelOverviewVisibleRect(
    ImVec2 sheet_origin, ImVec2 clip_min, ImVec2 clip_max, ImVec2 sheet_size,
    float zoom) {
  if (!std::isfinite(zoom) || zoom <= 0 || sheet_size.x <= 0 ||
      sheet_size.y <= 0) {
    return std::nullopt;
  }
  PixelOverviewViewport result{
      ImVec2(
          std::clamp((clip_min.x - sheet_origin.x) / zoom, 0.0f, sheet_size.x),
          std::clamp((clip_min.y - sheet_origin.y) / zoom, 0.0f, sheet_size.y)),
      ImVec2(
          std::clamp((clip_max.x - sheet_origin.x) / zoom, 0.0f, sheet_size.x),
          std::clamp((clip_max.y - sheet_origin.y) / zoom, 0.0f,
                     sheet_size.y))};
  if (result.min.x >= result.max.x || result.min.y >= result.max.y) {
    return std::nullopt;
  }
  return result;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_PIXEL_OVERVIEW_GEOMETRY_H_
