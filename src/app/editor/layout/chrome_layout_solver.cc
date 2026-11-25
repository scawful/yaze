#include "app/editor/layout/chrome_layout_solver.h"

#include <algorithm>
#include <cmath>

namespace yaze::editor {

namespace {

float SafeEm(float em) {
  return em > 1.0f ? em : 13.0f;
}

}  // namespace

float ChromeLayoutSolver::DefaultMinCanvasWidth(
    const gui::ViewportLayoutState& viewport, float em) {
  (void)em;
  const float viewport_width = viewport.work_size.x;
  switch (viewport.size_class) {
    case gui::SizeClass::kCompact:
      return viewport_width > 0.0f
                 ? std::min(260.0f, std::max(180.0f, viewport_width * 0.85f))
                 : 260.0f;
    case gui::SizeClass::kMedium:
      // Half-tile desktop (e.g. 720px) can dock 1 narrow sidebar when ~340px
      // canvas remains, and moves to overlay when two sidebars collide.
      return viewport_width > 0.0f ? std::min(340.0f, viewport_width * 0.48f)
                                   : 340.0f;
    case gui::SizeClass::kExpanded:
      // Decouple from raw em scaling so 150-200% UI scales do not push every
      // expanded desktop viewport into overlay mode.
      return viewport_width > 0.0f ? std::min(520.0f, viewport_width * 0.48f)
                                   : 520.0f;
  }
  return 520.0f;
}

float ChromeLayoutSolver::OverlayMargin(float viewport_width, float em) {
  const float unit = SafeEm(em);
  if (viewport_width > 0.0f &&
      viewport_width < gui::ViewportLayoutThresholds::kCompactEnterWidth) {
    return std::clamp(1.0f * unit, 8.0f, 16.0f);
  }
  return std::clamp(2.0f * unit, 20.0f, 48.0f);
}

ChromeLayoutMetrics ChromeLayoutSolver::SolveWorkspaceChrome(
    const ChromeLayoutInput& input) {
  ChromeLayoutMetrics metrics;
  const float viewport_width = input.viewport.work_size.x;
  const float em = SafeEm(input.viewport.font_size);

  metrics.show_activity_bar =
      input.viewport.size_class != gui::SizeClass::kCompact;
  metrics.use_compact_menu =
      input.viewport.size_class == gui::SizeClass::kCompact;
  metrics.single_pane_layout =
      input.viewport.size_class == gui::SizeClass::kCompact;
  metrics.two_pane_layout =
      input.viewport.size_class == gui::SizeClass::kMedium;
  metrics.suspend_ini_writes = input.viewport.ShouldSuspendIniWrites();
  metrics.suppress_external_viewports = input.viewport.tiling_wm_mode;
  metrics.max_docked_panes =
      input.viewport.size_class == gui::SizeClass::kCompact
          ? 1
          : (input.viewport.size_class == gui::SizeClass::kMedium ? 2 : 3);

  const float raw_activity = std::max(0.0f, input.activity_bar_width);
  metrics.effective_activity_bar_width =
      metrics.show_activity_bar ? raw_activity : 0.0f;

  const float left_width = std::max(0.0f, input.left_panel_width);
  const float right_width = std::max(0.0f, input.right_drawer_width);
  const float right_budget =
      std::max(right_width, std::max(0.0f, input.right_drawer_budget_width));

  metrics.min_canvas_width = input.min_canvas_width > 0.0f
                                 ? input.min_canvas_width
                                 : DefaultMinCanvasWidth(input.viewport, em);

  const float margin = OverlayMargin(viewport_width, em);
  metrics.max_overlay_drawer_width =
      viewport_width > 0.0f ? std::max(160.0f, viewport_width - margin)
                            : 360.0f;

  if (viewport_width <= 0.0f) {
    metrics.left_offset = metrics.effective_activity_bar_width + left_width;
    metrics.right_offset = right_width;
    metrics.side_panels_overlay = false;
    return metrics;
  }

  // Compact widths (< 620pt: Slide Over, yabai 1/3 tile) never dock side chrome
  // so the center workspace owns 100% of the viewport width.
  if (input.viewport.size_class == gui::SizeClass::kCompact) {
    metrics.side_panels_overlay = true;
    metrics.left_offset = 0.0f;
    metrics.right_offset = 0.0f;
    return metrics;
  }

  const float total_chrome =
      metrics.effective_activity_bar_width + left_width + right_budget;
  if ((viewport_width - total_chrome) < metrics.min_canvas_width) {
    metrics.side_panels_overlay = true;
    metrics.left_offset = metrics.effective_activity_bar_width;
    metrics.right_offset = 0.0f;
    return metrics;
  }

  metrics.side_panels_overlay = false;
  metrics.left_offset = metrics.effective_activity_bar_width + left_width;
  metrics.right_offset = right_width;
  return metrics;
}

RightDrawerBounds ChromeLayoutSolver::ResolveRightDrawerBounds(
    const RightDrawerBoundsInput& input) {
  const float em = SafeEm(input.em);
  const float viewport_width = input.viewport_width;
  const float margin = OverlayMargin(viewport_width, em);
  const float viewport_cap = viewport_width > 0.0f
                                 ? std::max(160.0f, viewport_width - margin)
                                 : 960.0f;

  float max_w = viewport_cap;
  if (input.max_em > 0.0f) {
    max_w = std::min(max_w, std::max(160.0f, input.max_em * em));
  }
  if (input.max_px_cap > 0.0f) {
    max_w = std::min(max_w, std::max(160.0f, input.max_px_cap));
  }
  max_w = std::max(160.0f, std::min(max_w, viewport_cap));

  const float raw_min =
      std::max(160.0f, std::max(input.min_em * em, input.min_px_floor));
  const float sane_min_cap =
      viewport_width >= gui::ViewportLayoutThresholds::kCompactEnterWidth
          ? std::max(160.0f, viewport_width * 0.40f)
          : max_w;

  RightDrawerBounds bounds;
  bounds.max_width = max_w;
  bounds.min_width = std::min({raw_min, sane_min_cap, max_w});
  const float preferred_raw =
      std::max(bounds.min_width, input.preferred_em * em);
  bounds.preferred_width =
      std::clamp(preferred_raw, bounds.min_width, bounds.max_width);

  const float requested = input.requested_width_px > 0.0f
                              ? input.requested_width_px
                              : bounds.preferred_width;
  bounds.clamped_width =
      std::clamp(requested, bounds.min_width, bounds.max_width);
  return bounds;
}

MenuBarLayoutPlan ChromeLayoutSolver::ResolveMenuBarLayout(
    float bar_width, float right_extras_width, float overflow_button_width,
    const std::vector<float>& item_widths,
    const gui::ViewportLayoutState& state) {
  MenuBarLayoutPlan plan;
  const float padding = SafeEm(state.font_size) * 0.6f;
  const float safe_extras = std::max(0.0f, right_extras_width);
  plan.max_menu_bar_x = std::max(0.0f, bar_width - safe_extras - padding);

  if (item_widths.empty()) {
    return plan;
  }

  if (state.IsCompact()) {
    plan.collapse_all_to_hamburger = true;
    plan.has_overflow_menu = true;
    plan.visible_menu_count = 0;
    return plan;
  }

  float total_width = 0.0f;
  for (float w : item_widths) {
    total_width += std::max(0.0f, w);
  }

  if (total_width <= plan.max_menu_bar_x) {
    plan.visible_menu_count = item_widths.size();
    return plan;
  }

  const float budget_with_overflow = std::max(
      0.0f, plan.max_menu_bar_x - std::max(0.0f, overflow_button_width));
  float used = 0.0f;
  std::size_t fit_count = 0;
  for (float w : item_widths) {
    const float safe_w = std::max(0.0f, w);
    if (used + safe_w <= budget_with_overflow) {
      used += safe_w;
      ++fit_count;
    } else {
      break;
    }
  }

  plan.visible_menu_count = fit_count;
  plan.has_overflow_menu = (fit_count < item_widths.size());
  plan.collapse_all_to_hamburger = (fit_count == 0);
  return plan;
}

ConstrainedModalSize ChromeLayoutSolver::ConstrainModalSize(
    const ImVec2& desired_size, const ImVec2& min_size,
    const ImVec2& viewport_work_size, float max_fraction) {
  ConstrainedModalSize result;
  const float clamped_fraction = std::clamp(max_fraction, 0.25f, 1.0f);
  const float avail_x =
      viewport_work_size.x > 0.0f
          ? std::max(120.0f, viewport_work_size.x * clamped_fraction)
          : std::max(desired_size.x, min_size.x);
  const float avail_y =
      viewport_work_size.y > 0.0f
          ? std::max(120.0f, viewport_work_size.y * clamped_fraction)
          : std::max(desired_size.y, min_size.y);

  result.max_size = ImVec2(avail_x, avail_y);
  result.min_size = ImVec2(std::max(100.0f, std::min(min_size.x, avail_x)),
                           std::max(100.0f, std::min(min_size.y, avail_y)));
  result.initial_size =
      ImVec2(std::clamp(desired_size.x, result.min_size.x, result.max_size.x),
             std::clamp(desired_size.y, result.min_size.y, result.max_size.y));
  return result;
}

}  // namespace yaze::editor
