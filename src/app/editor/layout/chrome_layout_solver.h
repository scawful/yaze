#ifndef YAZE_APP_EDITOR_LAYOUT_CHROME_LAYOUT_SOLVER_H_
#define YAZE_APP_EDITOR_LAYOUT_CHROME_LAYOUT_SOLVER_H_

#include <cstddef>
#include <vector>

#include "app/gui/layout/viewport_layout_state.h"
#include "imgui/imgui.h"

namespace yaze::editor {

struct ChromeLayoutInput {
  gui::ViewportLayoutState viewport;
  float activity_bar_width = 48.0f;
  float left_panel_width = 0.0f;
  float right_drawer_width = 0.0f;
  float right_drawer_budget_width = 0.0f;
  // <= 0 selects an adaptive em-based minimum canvas width for SizeClass.
  float min_canvas_width = 0.0f;
};

struct ChromeLayoutMetrics {
  bool show_activity_bar = true;
  bool side_panels_overlay = false;
  bool use_compact_menu = false;
  bool single_pane_layout = false;
  bool two_pane_layout = false;
  bool suspend_ini_writes = false;
  bool suppress_external_viewports = false;
  float effective_activity_bar_width = 48.0f;
  float left_offset = 0.0f;
  float right_offset = 0.0f;
  float min_canvas_width = 640.0f;
  float max_overlay_drawer_width = 360.0f;
  int max_docked_panes = 3;
};

struct RightDrawerBoundsInput {
  float em = 13.0f;
  float viewport_width = 1280.0f;
  float min_em = 20.0f;
  float preferred_em = 24.0f;
  float max_em = 46.0f;
  // Minimum pixel floor honored when viewport allows; clamped down safely on
  // narrow viewports such as 320pt Slide Over or 480px tilings.
  float min_px_floor = 0.0f;
  float max_px_cap = 0.0f;
  float requested_width_px = 0.0f;
};

struct RightDrawerBounds {
  float min_width = 240.0f;
  float max_width = 600.0f;
  float preferred_width = 320.0f;
  float clamped_width = 320.0f;
};

struct MenuBarLayoutPlan {
  bool collapse_all_to_hamburger = false;
  bool has_overflow_menu = false;
  std::size_t visible_menu_count = 0;
  float max_menu_bar_x = 0.0f;
};

struct DockspaceBoundsInput {
  ImVec2 viewport_work_pos = ImVec2(0.0f, 0.0f);
  ImVec2 viewport_work_size = ImVec2(0.0f, 0.0f);
  ChromeLayoutMetrics chrome;
  float top_inset = 0.0f;
  float bottom_inset = 0.0f;
};

struct DockspaceBounds {
  ImVec2 pos = ImVec2(0.0f, 0.0f);
  ImVec2 size = ImVec2(0.0f, 0.0f);
};

struct FloatingWindowWorkArea {
  ImVec2 pos = ImVec2(0.0f, 0.0f);
  ImVec2 size = ImVec2(0.0f, 0.0f);
};

struct FloatingWindowBoundsInput {
  ImVec2 pos = ImVec2(0.0f, 0.0f);
  ImVec2 size = ImVec2(0.0f, 0.0f);
  std::vector<FloatingWindowWorkArea> work_areas;
  FloatingWindowWorkArea fallback_work_area;
  float min_visible_width = 96.0f;
  float min_visible_height = 48.0f;
  bool clamp_entire_window = false;
};

struct FloatingWindowBoundsResult {
  ImVec2 pos = ImVec2(0.0f, 0.0f);
  ImVec2 size = ImVec2(0.0f, 0.0f);
  bool pos_changed = false;
  bool size_changed = false;
};

struct ConstrainedModalSize {
  ImVec2 initial_size = ImVec2(0.0f, 0.0f);
  ImVec2 min_size = ImVec2(0.0f, 0.0f);
  ImVec2 max_size = ImVec2(0.0f, 0.0f);
};

class ChromeLayoutSolver {
 public:
  static float DefaultMinCanvasWidth(const gui::ViewportLayoutState& viewport,
                                     float em);

  static float OverlayMargin(float viewport_width, float em);

  static ChromeLayoutMetrics SolveWorkspaceChrome(
      const ChromeLayoutInput& input);

  static DockspaceBounds ResolveDockspaceBounds(
      const DockspaceBoundsInput& input);

  static FloatingWindowBoundsResult ClampFloatingWindowToWorkAreas(
      const FloatingWindowBoundsInput& input);

  static RightDrawerBounds ResolveRightDrawerBounds(
      const RightDrawerBoundsInput& input);

  static MenuBarLayoutPlan ResolveMenuBarLayout(
      float bar_width, float right_extras_width, float overflow_button_width,
      const std::vector<float>& item_widths,
      const gui::ViewportLayoutState& state);

  static ConstrainedModalSize ConstrainModalSize(
      const ImVec2& desired_size, const ImVec2& min_size,
      const ImVec2& viewport_work_size, float max_fraction = 0.95f);
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_LAYOUT_CHROME_LAYOUT_SOLVER_H_
