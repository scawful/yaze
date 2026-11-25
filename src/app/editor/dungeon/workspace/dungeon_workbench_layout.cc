#include "app/editor/dungeon/workspace/dungeon_workbench_layout.h"

#include <algorithm>

#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/panel_splitter.h"

namespace yaze::editor {

float ResolveDungeonWorkbenchNearbyHeight(float width, float height,
                                          float requested_height,
                                          float item_spacing) {
  const float spare = height - width - std::max(item_spacing, 0.0f);
  const float preview_height = std::min(requested_height, spare);
  const float min_preview = gui::ScaledPx(80.0f);
  return width > 0.0f && preview_height >= min_preview ? preview_height : 0.0f;
}

bool DrawDungeonWorkbenchVerticalSplitter(const char* id, float height,
                                          float* pane_width, float min_width,
                                          float max_width,
                                          bool resize_from_left_edge,
                                          float collapse_threshold) {
  gui::VerticalPanelSplitterOptions options;
  options.invert_delta = resize_from_left_edge;
  options.collapse_threshold = collapse_threshold * gui::GetEffectiveUiScale();
  return gui::DrawVerticalPanelSplitter(id, height, pane_width, min_width,
                                        max_width, options)
      .collapse_requested;
}

}  // namespace yaze::editor
