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

  metrics.effective_activity_bar_width =
      std::min(metrics.effective_activity_bar_width, viewport_width);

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
      viewport_width > 0.0f ? std::max(160.0f, viewport_width * 0.40f) : max_w;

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

namespace {

bool IsFiniteFloat(float v) {
  return (v == v) && ((v - v) == 0.0f);
}

float FiniteOrZero(float v) {
  return IsFiniteFloat(v) ? v : 0.0f;
}

float AbsDiff(float a, float b) {
  return a > b ? (a - b) : (b - a);
}

bool IsValidWorkArea(const FloatingWindowWorkArea& area) {
  return IsFiniteFloat(area.pos.x) && IsFiniteFloat(area.pos.y) &&
         IsFiniteFloat(area.size.x) && IsFiniteFloat(area.size.y) &&
         area.size.x > 1.0f && area.size.y > 1.0f;
}

float RectOverlapArea(const ImVec2& pos_a, const ImVec2& size_a,
                      const ImVec2& pos_b, const ImVec2& size_b) {
  const float x0 = std::max(pos_a.x, pos_b.x);
  const float y0 = std::max(pos_a.y, pos_b.y);
  const float x1 = std::min(pos_a.x + size_a.x, pos_b.x + size_b.x);
  const float y1 = std::min(pos_a.y + size_a.y, pos_b.y + size_b.y);
  const float w = x1 - x0;
  const float h = y1 - y0;
  return (w > 0.0f && h > 0.0f) ? (w * h) : 0.0f;
}

float RectDistanceSq(const ImVec2& pos_a, const ImVec2& size_a,
                     const ImVec2& pos_b, const ImVec2& size_b) {
  const float ax1 = pos_a.x + size_a.x;
  const float ay1 = pos_a.y + size_a.y;
  const float bx1 = pos_b.x + size_b.x;
  const float by1 = pos_b.y + size_b.y;
  float dx = 0.0f;
  if (ax1 < pos_b.x) {
    dx = pos_b.x - ax1;
  } else if (pos_a.x > bx1) {
    dx = pos_a.x - bx1;
  }
  float dy = 0.0f;
  if (ay1 < pos_b.y) {
    dy = pos_b.y - ay1;
  } else if (pos_a.y > by1) {
    dy = pos_a.y - by1;
  }
  return dx * dx + dy * dy;
}

}  // namespace

DockspaceBounds ChromeLayoutSolver::ResolveDockspaceBounds(
    const DockspaceBoundsInput& input) {
  DockspaceBounds bounds;
  bounds.pos = ImVec2(FiniteOrZero(input.viewport_work_pos.x),
                      FiniteOrZero(input.viewport_work_pos.y));
  const float work_w = std::max(0.0f, FiniteOrZero(input.viewport_work_size.x));
  const float work_h = std::max(0.0f, FiniteOrZero(input.viewport_work_size.y));
  if (work_w <= 0.0f || work_h <= 0.0f) {
    return bounds;
  }

  const float raw_left = std::max(0.0f, FiniteOrZero(input.chrome.left_offset));
  const float raw_right =
      std::max(0.0f, FiniteOrZero(input.chrome.right_offset));
  const float raw_top = std::max(0.0f, FiniteOrZero(input.top_inset));
  const float raw_bottom = std::max(0.0f, FiniteOrZero(input.bottom_inset));

  const float eff_left = std::min(raw_left, work_w);
  const float eff_right =
      std::min(raw_right, std::max(0.0f, work_w - eff_left));
  const float eff_top = std::min(raw_top, work_h);
  const float eff_bottom =
      std::min(raw_bottom, std::max(0.0f, work_h - eff_top));

  bounds.pos = ImVec2(bounds.pos.x + eff_left, bounds.pos.y + eff_top);
  bounds.size = ImVec2(std::max(1.0f, work_w - eff_left - eff_right),
                       std::max(1.0f, work_h - eff_top - eff_bottom));
  return bounds;
}

FloatingWindowBoundsResult ChromeLayoutSolver::ClampFloatingWindowToWorkAreas(
    const FloatingWindowBoundsInput& input) {
  FloatingWindowBoundsResult result;
  result.pos = input.pos;
  result.size = input.size;

  std::vector<FloatingWindowWorkArea> valid_areas;
  valid_areas.reserve(input.work_areas.size());
  for (const auto& area : input.work_areas) {
    if (IsValidWorkArea(area)) {
      valid_areas.push_back(area);
    }
  }
  if (valid_areas.empty() && IsValidWorkArea(input.fallback_work_area)) {
    valid_areas.push_back(input.fallback_work_area);
  }
  if (valid_areas.empty()) {
    return result;
  }

  const FloatingWindowWorkArea& default_area = valid_areas.front();
  const bool pos_finite =
      IsFiniteFloat(input.pos.x) && IsFiniteFloat(input.pos.y);
  const bool size_finite =
      IsFiniteFloat(input.size.x) && IsFiniteFloat(input.size.y);

  ImVec2 clean_size(size_finite ? std::max(0.0f, input.size.x) : 320.0f,
                    size_finite ? std::max(0.0f, input.size.y) : 240.0f);
  ImVec2 clean_pos(pos_finite ? input.pos.x : default_area.pos.x,
                   pos_finite ? input.pos.y : default_area.pos.y);

  const ImVec2 probe_size(std::max(1.0f, clean_size.x),
                          std::max(1.0f, clean_size.y));
  const ImVec2 title_probe_size(probe_size.x, std::min(32.0f, probe_size.y));

  // Prefer the work area hosting the window's title bar band first (for
  // stacked monitors), otherwise pick the area with greatest overlap.
  int best_idx = -1;
  float best_title_overlap = 0.0f;
  float best_body_overlap = 0.0f;
  for (int i = 0; i < static_cast<int>(valid_areas.size()); ++i) {
    const auto& area = valid_areas[i];
    const float title_overlap =
        RectOverlapArea(clean_pos, title_probe_size, area.pos, area.size);
    const float body_overlap =
        RectOverlapArea(clean_pos, probe_size, area.pos, area.size);
    if (title_overlap > best_title_overlap ||
        (title_overlap == best_title_overlap && title_overlap > 0.0f &&
         body_overlap > best_body_overlap)) {
      best_idx = i;
      best_title_overlap = title_overlap;
      best_body_overlap = body_overlap;
    } else if (best_title_overlap <= 0.0f && body_overlap > best_body_overlap) {
      best_idx = i;
      best_body_overlap = body_overlap;
    }
  }

  const bool had_overlap = (best_idx >= 0 && best_body_overlap > 0.0f);
  if (best_idx < 0) {
    float best_dist_sq = -1.0f;
    for (int i = 0; i < static_cast<int>(valid_areas.size()); ++i) {
      const auto& area = valid_areas[i];
      const float dist_sq =
          RectDistanceSq(clean_pos, probe_size, area.pos, area.size);
      if (best_dist_sq < 0.0f || dist_sq < best_dist_sq) {
        best_dist_sq = dist_sq;
        best_idx = i;
      }
    }
  }

  const FloatingWindowWorkArea& target = valid_areas[best_idx];

  ImVec2 clamped_size = clean_size;
  if (clamped_size.x > 0.0f) {
    clamped_size.x = std::min(clamped_size.x, target.size.x);
  }
  if (clamped_size.y > 0.0f) {
    clamped_size.y = std::min(clamped_size.y, target.size.y);
  }

  const bool clamp_full = input.clamp_entire_window || !had_overlap;
  float min_x = target.pos.x;
  float max_x =
      std::max(target.pos.x, target.pos.x + target.size.x - clamped_size.x);
  // Protect the macOS menu bar / top edge so the title bar stays grab-able.
  float min_y = target.pos.y;
  float max_y =
      std::max(target.pos.y, target.pos.y + target.size.y - clamped_size.y);

  if (!clamp_full) {
    const float span_w = clamped_size.x > 0.0f ? clamped_size.x : target.size.x;
    const float span_h = clamped_size.y > 0.0f ? clamped_size.y : target.size.y;
    const float min_vis_w = std::clamp(FiniteOrZero(input.min_visible_width),
                                       1.0f, std::min(span_w, target.size.x));
    const float min_vis_h = std::clamp(FiniteOrZero(input.min_visible_height),
                                       1.0f, std::min(span_h, target.size.y));
    min_x = target.pos.x - clamped_size.x + min_vis_w;
    max_x = target.pos.x + target.size.x - min_vis_w;
    if (min_x > max_x) {
      min_x = target.pos.x;
      max_x =
          std::max(target.pos.x, target.pos.x + target.size.x - clamped_size.x);
    }
    max_y = std::max(min_y, target.pos.y + target.size.y - min_vis_h);
  }

  const ImVec2 clamped_pos(std::clamp(clean_pos.x, min_x, max_x),
                           std::clamp(clean_pos.y, min_y, max_y));

  result.pos = clamped_pos;
  result.size = clamped_size;
  result.pos_changed = !pos_finite ||
                       AbsDiff(clamped_pos.x, input.pos.x) > 0.25f ||
                       AbsDiff(clamped_pos.y, input.pos.y) > 0.25f;
  result.size_changed = !size_finite ||
                        AbsDiff(clamped_size.x, input.size.x) > 0.25f ||
                        AbsDiff(clamped_size.y, input.size.y) > 0.25f;
  return result;
}

}  // namespace yaze::editor
