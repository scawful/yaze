#ifndef YAZE_APP_GUI_WIDGETS_PANEL_SPLITTER_H_
#define YAZE_APP_GUI_WIDGETS_PANEL_SPLITTER_H_

#include <optional>

#include "imgui/imgui.h"

namespace yaze::gui {

struct VerticalPanelSplitterOptions {
  // Interactive strip thickness in pixels (<= 0 uses UIConfig::kSplitterWidth).
  float width = 0.0f;
  // Set true when resizing a pane from its left edge (negative MouseDelta.x
  // widens the pane).
  bool invert_delta = false;
  // Optional collapse threshold in pixels; when dragging proposes a size
  // below this threshold, collapse_requested is reported and *size clamps to
  // min_size.
  std::optional<float> collapse_threshold;
  // Optional value applied to *size when double-clicked.
  std::optional<float> reset_value;
  const char* collapse_tooltip = "Collapse pane";
  bool show_width_tooltip = true;
  // Draw the visual rule at `screen_pos.x + edge_line_x_offset` instead of the
  // horizontal midpoint of the splitter rect (useful for window-edge handles).
  bool draw_line_at_edge = false;
  float edge_line_x_offset = 0.0f;
  // Restore cursor to its position prior to DrawVerticalPanelSplitterAt.
  bool restore_cursor = false;
};

struct HorizontalPanelSplitterOptions {
  // Interactive strip thickness in pixels (<= 0 uses UIConfig::kSplitterWidth).
  float height = 0.0f;
  // Optional explicit width in pixels (<= 0 fills ContentRegionAvail().x).
  float width = 0.0f;
  // Set true when dragging upward increases *value.
  bool invert_delta = false;
  const char* tooltip = nullptr;
  bool draw_line = true;
};

struct PanelSplitterResult {
  bool hovered = false;
  bool active = false;
  bool dragging = false;
  bool deactivated = false;
  bool collapse_requested = false;
  bool reset_requested = false;
};

// Draws a vertical interactive resize splitter at the current cursor position
// and mutates *size within [min_size, max_size].
PanelSplitterResult DrawVerticalPanelSplitter(
    const char* id, float height, float* size, float min_size, float max_size,
    const VerticalPanelSplitterOptions& options = {});

// Draws a vertical interactive resize splitter at `screen_pos` (for inset edge
// handles inside a window).
PanelSplitterResult DrawVerticalPanelSplitterAt(
    const char* id, const ImVec2& screen_pos, float height, float* size,
    float min_size, float max_size,
    const VerticalPanelSplitterOptions& options = {});

// Draws a horizontal interactive resize splitter at the current cursor position
// and mutates *value within [min_value, max_value]. `delta_scale` converts
// MouseDelta.y pixels into units of *value (use 1.0f / avail_height for
// normalized fraction splits).
PanelSplitterResult DrawHorizontalPanelSplitter(
    const char* id, float* value, float min_value, float max_value,
    float delta_scale = 1.0f,
    const HorizontalPanelSplitterOptions& options = {});

}  // namespace yaze::gui

#endif  // YAZE_APP_GUI_WIDGETS_PANEL_SPLITTER_H_
