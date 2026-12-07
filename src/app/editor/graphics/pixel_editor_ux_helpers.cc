#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/editor/graphics/pixel_editor_ux_helpers.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui_internal.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

bool ShouldHandlePixelEditorShortcuts(const PixelEditorShortcutGateInput& in) {
  return in.editor_keys_allowed && in.window_focused && !in.want_text_input &&
         !in.any_item_active && !in.any_popup_open;
}

bool IsPixelZoomResetShortcut(bool key_0_pressed, bool key_ctrl, bool key_super,
                              bool key_alt, bool key_shift) {
  (void)key_ctrl;
  (void)key_super;
  return key_0_pressed && !key_alt && !key_shift;
}

bool ShouldCancelPixelStroke(bool is_drawing, bool want_text_input,
                             bool esc_pressed, bool right_clicked,
                             bool shift_held) {
  if (!is_drawing || want_text_input) {
    return false;
  }
  return esc_pressed || (right_clicked && !shift_held);
}

PixelSymmetryBounds ComputePixelSymmetryBounds(int x, int y,
                                               PixelSymmetryScope scope,
                                               bool selection_active, int sel_x,
                                               int sel_y, int sel_w, int sel_h,
                                               int canvas_w, int canvas_h) {
  if (canvas_w <= 0 || canvas_h <= 0) {
    return {};
  }
  const int max_canvas_x = canvas_w - 1;
  const int max_canvas_y = canvas_h - 1;
  if (scope == PixelSymmetryScope::kSelection && selection_active &&
      sel_w > 0 && sel_h > 0) {
    const int min_x = std::clamp(sel_x, 0, max_canvas_x);
    const int min_y = std::clamp(sel_y, 0, max_canvas_y);
    const int max_x = std::clamp(sel_x + sel_w - 1, min_x, max_canvas_x);
    const int max_y = std::clamp(sel_y + sel_h - 1, min_y, max_canvas_y);
    return PixelSymmetryBounds{min_x, min_y, max_x, max_y};
  }
  const int cell = scope == PixelSymmetryScope::kTile8x8 ? 8 : 16;
  const int bx = (std::clamp(x, 0, max_canvas_x) / cell) * cell;
  const int by = (std::clamp(y, 0, max_canvas_y) / cell) * cell;
  return PixelSymmetryBounds{
      bx,
      by,
      std::min(max_canvas_x, bx + cell - 1),
      std::min(max_canvas_y, by + cell - 1),
  };
}

std::vector<PixelPoint> ComputePixelSymmetryTargets(
    int x, int y, PixelSymmetryMode mode, const PixelSymmetryBounds& bounds) {
  std::vector<PixelPoint> targets;
  targets.reserve(4);
  targets.push_back(PixelPoint{x, y});

  if (mode == PixelSymmetryMode::kNone) {
    return targets;
  }
  if (x < bounds.min_x || x > bounds.max_x || y < bounds.min_y ||
      y > bounds.max_y) {
    return targets;
  }

  auto push_unique = [&](int tx, int ty) {
    const PixelPoint pt{tx, ty};
    if (std::find(targets.begin(), targets.end(), pt) == targets.end()) {
      targets.push_back(pt);
    }
  };

  const int mx = bounds.min_x + (bounds.max_x - x);
  const int my = bounds.min_y + (bounds.max_y - y);
  if (mode == PixelSymmetryMode::kMirrorX ||
      mode == PixelSymmetryMode::kFourWay) {
    push_unique(mx, y);
  }
  if (mode == PixelSymmetryMode::kMirrorY ||
      mode == PixelSymmetryMode::kFourWay) {
    push_unique(x, my);
  }
  if (mode == PixelSymmetryMode::kFourWay) {
    push_unique(mx, my);
  }
  return targets;
}

std::optional<PixelMutationBounds> ComputePixelMutationBounds(
    absl::Span<const uint8_t> before, absl::Span<const uint8_t> after,
    int width, int height) {
  if (width <= 0 || height <= 0) {
    return std::nullopt;
  }
  const size_t expected =
      static_cast<size_t>(width) * static_cast<size_t>(height);
  if (before.size() < expected || after.size() < expected) {
    return std::nullopt;
  }
  int min_x = width;
  int min_y = height;
  int max_x = -1;
  int max_y = -1;
  int count = 0;
  for (int y = 0; y < height; ++y) {
    const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(width);
    for (int x = 0; x < width; ++x) {
      if (before[row_off + static_cast<size_t>(x)] !=
          after[row_off + static_cast<size_t>(x)]) {
        min_x = std::min(min_x, x);
        min_y = std::min(min_y, y);
        max_x = std::max(max_x, x);
        max_y = std::max(max_y, y);
        ++count;
      }
    }
  }
  if (count == 0) {
    return std::nullopt;
  }
  return PixelMutationBounds{min_x, min_y, max_x, max_y, count};
}

int RestoreSheetPixelsToSnapshot(zelda3::GraphicsSheetStore::Edit& edit) {
  if (!edit.ok()) {
    return 0;
  }
  const auto& before = edit.before();
  const auto current = edit.pixels();
  const size_t total = std::min(before.size(), current.size());
  constexpr int kWidth =
      static_cast<int>(zelda3::GraphicsSheetStore::kSheetWidth);
  int restored = 0;
  for (size_t i = 0; i < total; ++i) {
    if (current[i] != before[i]) {
      const int x = static_cast<int>(i % static_cast<size_t>(kWidth));
      const int y = static_cast<int>(i / static_cast<size_t>(kWidth));
      edit.Set(x, y, before[i]);
      ++restored;
    }
  }
  return restored;
}

void PixelChangePingState::Trigger(uint16_t target_sheet,
                                   std::optional<uint64_t> target_scratch_id,
                                   const PixelMutationBounds& dirty_bounds,
                                   double now_sec, double duration_sec) {
  if (dirty_bounds.changed_pixels <= 0 || duration_sec <= 0.0) {
    Clear();
    return;
  }
  active = true;
  sheet_id = target_sheet;
  scratch_asset_id = target_scratch_id;
  bounds = dirty_bounds;
  start_time = now_sec;
  duration = duration_sec;
}

void PixelChangePingState::Clear() {
  active = false;
  scratch_asset_id.reset();
  bounds = {};
}

bool PixelChangePingState::MatchesTarget(
    uint16_t target_sheet, std::optional<uint64_t> target_scratch_id) const {
  if (scratch_asset_id.has_value() || target_scratch_id.has_value()) {
    return scratch_asset_id == target_scratch_id;
  }
  return sheet_id == target_sheet;
}

float PixelChangePingState::AlphaAt(double now_sec, bool reduced_motion) const {
  if (!active || duration <= 0.0) {
    return 0.0f;
  }
  const double effective_duration =
      reduced_motion ? std::min(duration, kReducedMotionDurationSec) : duration;
  const double elapsed = now_sec - start_time;
  if (elapsed < 0.0 || elapsed >= effective_duration) {
    return 0.0f;
  }
  if (reduced_motion) {
    return 0.65f;
  }
  const float t = static_cast<float>(elapsed / effective_duration);
  const float ease_out = 1.0f - (t * t);
  return 0.88f * std::clamp(ease_out, 0.0f, 1.0f);
}

void PixelHistoryPingObserver::Sync(uint16_t sheet_id,
                                    std::optional<uint64_t> scratch_id,
                                    absl::Span<const uint8_t> current_pixels,
                                    int width, int height, size_t undo_size,
                                    size_t redo_size) {
  initialized = true;
  last_sheet_id = sheet_id;
  last_scratch_id = scratch_id;
  last_width = width;
  last_height = height;
  last_undo_size = undo_size;
  last_redo_size = redo_size;
  last_pixels.assign(current_pixels.begin(), current_pixels.end());
}

bool PixelHistoryPingObserver::Observe(uint16_t sheet_id,
                                       std::optional<uint64_t> scratch_id,
                                       absl::Span<const uint8_t> current_pixels,
                                       int width, int height, size_t undo_size,
                                       size_t redo_size, bool is_drawing,
                                       double now_sec,
                                       PixelChangePingState* ping) {
  if (width <= 0 || height <= 0 || current_pixels.empty()) {
    return false;
  }
  const bool target_changed = !initialized || last_sheet_id != sheet_id ||
                              last_scratch_id != scratch_id ||
                              last_width != width || last_height != height;
  if (target_changed) {
    Sync(sheet_id, scratch_id, current_pixels, width, height, undo_size,
         redo_size);
    return false;
  }
  if (is_drawing) {
    return false;
  }

  bool triggered = false;
  const bool is_undo_step =
      undo_size < last_undo_size && redo_size > last_redo_size;
  const bool is_redo_step =
      undo_size > last_undo_size && redo_size < last_redo_size;
  if ((is_undo_step || is_redo_step) && ping != nullptr) {
    if (auto dirty = ComputePixelMutationBounds(last_pixels, current_pixels,
                                                width, height);
        dirty.has_value()) {
      ping->Trigger(sheet_id, scratch_id, *dirty, now_sec);
      triggered = true;
    }
  }

  last_undo_size = undo_size;
  last_redo_size = redo_size;
  if (last_pixels.size() != current_pixels.size() ||
      !std::equal(last_pixels.begin(), last_pixels.end(),
                  current_pixels.begin())) {
    last_pixels.assign(current_pixels.begin(), current_pixels.end());
  }
  return triggered;
}

void DrawPixelSymmetryAxisGuide(ImDrawList* draw_list, ImVec2 canvas_origin,
                                float zoom, PixelSymmetryMode mode,
                                const PixelSymmetryBounds& bounds) {
  if (draw_list == nullptr || mode == PixelSymmetryMode::kNone ||
      zoom <= 0.0f) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 axis_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.85f)));
  const ImU32 cell_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.32f)));

  const ImVec2 cell_min(canvas_origin.x + bounds.min_x * zoom,
                        canvas_origin.y + bounds.min_y * zoom);
  const ImVec2 cell_max(canvas_origin.x + (bounds.max_x + 1) * zoom,
                        canvas_origin.y + (bounds.max_y + 1) * zoom);
  draw_list->AddRect(cell_min, cell_max, cell_col, 0.0f, 1.0f);

  if (mode == PixelSymmetryMode::kMirrorX ||
      mode == PixelSymmetryMode::kFourWay) {
    const float mid_x =
        canvas_origin.x + (bounds.min_x + bounds.max_x + 1) * 0.5f * zoom;
    draw_list->AddLine(ImVec2(mid_x, cell_min.y), ImVec2(mid_x, cell_max.y),
                       axis_col, 1.5f);
  }
  if (mode == PixelSymmetryMode::kMirrorY ||
      mode == PixelSymmetryMode::kFourWay) {
    const float mid_y =
        canvas_origin.y + (bounds.min_y + bounds.max_y + 1) * 0.5f * zoom;
    draw_list->AddLine(ImVec2(cell_min.x, mid_y), ImVec2(cell_max.x, mid_y),
                       axis_col, 1.5f);
  }
}

void DrawPixelShapeDragPreview(ImDrawList* draw_list, ImVec2 start_screen,
                               ImVec2 end_screen, PixelTool tool) {
  if (draw_list == nullptr) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 preview_line_color = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.selection_primary.WithAlpha(0.78f)));
  if (tool == PixelTool::kLine) {
    draw_list->AddLine(start_screen, end_screen, preview_line_color, 2.0f);
  } else if (tool == PixelTool::kRectangle) {
    // Dragging up or left puts end before start; ImGui 1.93 draws nothing
    // for an inverted rect.
    draw_list->AddRect(ImMin(start_screen, end_screen),
                       ImMax(start_screen, end_screen), preview_line_color,
                       0.0f, 2.0f);
  }
}

void DrawPixelBrushAndSymmetryPreview(ImDrawList* draw_list,
                                      ImVec2 canvas_origin, float zoom,
                                      int cursor_x, int cursor_y, int canvas_w,
                                      int canvas_h, PixelTool tool,
                                      int brush_size, PixelSymmetryMode mode,
                                      const PixelSymmetryBounds& bounds) {
  if (draw_list == nullptr || zoom <= 0.0f || canvas_w <= 0 || canvas_h <= 0) {
    return;
  }
  const bool supports_footprint = tool == PixelTool::kPencil ||
                                  tool == PixelTool::kBrush ||
                                  tool == PixelTool::kEraser;
  if (!supports_footprint) {
    return;
  }

  const int effective_brush =
      tool == PixelTool::kPencil ? 1 : std::clamp(brush_size, 1, 8);
  const int half = effective_brush / 2;

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const gui::Color primary_tone =
      (tool == PixelTool::kEraser) ? theme.error : theme.success;
  const gui::Color mirror_tone = theme.accent;

  const ImU32 primary_fill = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(primary_tone.WithAlpha(0.20f)));
  const ImU32 primary_outline = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(primary_tone.WithAlpha(0.82f)));
  const ImU32 mirror_fill = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(mirror_tone.WithAlpha(0.18f)));
  const ImU32 mirror_outline = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(mirror_tone.WithAlpha(0.88f)));

  const auto targets =
      ComputePixelSymmetryTargets(cursor_x, cursor_y, mode, bounds);
  for (size_t i = 0; i < targets.size(); ++i) {
    const int min_px = std::clamp(targets[i].x - half, 0, canvas_w - 1);
    const int min_py = std::clamp(targets[i].y - half, 0, canvas_h - 1);
    const int max_px =
        std::clamp(targets[i].x + (effective_brush - half), 1, canvas_w);
    const int max_py =
        std::clamp(targets[i].y + (effective_brush - half), 1, canvas_h);
    const ImVec2 rect_min(canvas_origin.x + min_px * zoom,
                          canvas_origin.y + min_py * zoom);
    const ImVec2 rect_max(canvas_origin.x + max_px * zoom,
                          canvas_origin.y + max_py * zoom);
    const bool is_primary = (i == 0);
    draw_list->AddRectFilled(rect_min, rect_max,
                             is_primary ? primary_fill : mirror_fill);
    draw_list->AddRect(rect_min, rect_max,
                       is_primary ? primary_outline : mirror_outline, 0.0f,
                       is_primary ? 1.0f : 1.25f);
  }
}

void DrawPixelChangePing(ImDrawList* draw_list, ImVec2 canvas_origin,
                         float zoom, PixelChangePingState* ping,
                         uint16_t sheet_id,
                         std::optional<uint64_t> scratch_asset_id,
                         double now_sec, bool reduced_motion) {
  if (draw_list == nullptr || ping == nullptr || !ping->active ||
      zoom <= 0.0f) {
    return;
  }
  if (!ping->MatchesTarget(sheet_id, scratch_asset_id)) {
    return;
  }
  const float alpha = ping->AlphaAt(now_sec, reduced_motion);
  if (alpha <= 0.0f) {
    ping->Clear();
    return;
  }

  const float expand = reduced_motion ? 0.0f : (1.0f - alpha) * 2.5f;
  const ImVec2 rect_min(canvas_origin.x + ping->bounds.min_x * zoom - expand,
                        canvas_origin.y + ping->bounds.min_y * zoom - expand);
  const ImVec2 rect_max(
      canvas_origin.x + (ping->bounds.max_x + 1) * zoom + expand,
      canvas_origin.y + (ping->bounds.max_y + 1) * zoom + expand);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 fill_col = ImGui::GetColorU32(gui::ConvertColorToImVec4(
      theme.selection_primary.WithAlpha(alpha * 0.16f)));
  const ImU32 outline_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.selection_primary.WithAlpha(alpha)));
  draw_list->AddRectFilled(rect_min, rect_max, fill_col, 2.0f);
  draw_list->AddRect(rect_min, rect_max, outline_col, 2.0f, 2.0f);
}

void DrawActualSizeTilePreviewOverlay(ImDrawList* draw_list,
                                      ImVec2 viewport_min, ImVec2 viewport_size,
                                      const gfx::Bitmap& sheet, int cursor_x,
                                      int cursor_y, int preview_scale) {
  if (draw_list == nullptr || !sheet.is_active() || !sheet.texture() ||
      sheet.width() < 16 || sheet.height() < 16 || viewport_size.x < 110.0f ||
      viewport_size.y < 84.0f) {
    return;
  }

  const int clamped_x = std::clamp(cursor_x, 0, sheet.width() - 1);
  const int clamped_y = std::clamp(cursor_y, 0, sheet.height() - 1);
  const int block_x = std::min((clamped_x / 16) * 16, sheet.width() - 16);
  const int block_y = std::min((clamped_y / 16) * 16, sheet.height() - 16);

  const float u0 =
      static_cast<float>(block_x) / static_cast<float>(sheet.width());
  const float v0 =
      static_cast<float>(block_y) / static_cast<float>(sheet.height());
  const float u1 =
      static_cast<float>(block_x + 16) / static_cast<float>(sheet.width());
  const float v1 =
      static_cast<float>(block_y + 16) / static_cast<float>(sheet.height());

  const bool show_1x = (preview_scale == 1 || preview_scale == 0);
  const bool show_2x = (preview_scale == 2 || preview_scale == 0);
  constexpr float kPad = 6.0f;
  constexpr float kGap = 6.0f;
  constexpr float kMargin = 8.0f;

  gui::ScopedTabularFont tabular_font;
  char caption[32];
  const int block_idx = (block_y / 16) * (sheet.width() / 16) + (block_x / 16);
  const char* scale_label =
      (show_1x && show_2x) ? "1x/2x" : (show_2x ? "2x" : "1x");
  std::snprintf(caption, sizeof(caption), "Blk %02X %s", block_idx,
                scale_label);
  const ImVec2 label_size = ImGui::CalcTextSize(caption);

  const float content_w = (show_1x ? 16.0f : 0.0f) +
                          ((show_1x && show_2x) ? kGap : 0.0f) +
                          (show_2x ? 32.0f : 0.0f);
  const float content_h = show_2x ? 32.0f : 16.0f;
  const float card_w = std::max(content_w, label_size.x) + kPad * 2.0f;
  const float card_h = content_h + label_size.y + kPad * 2.0f + 4.0f;

  const ImVec2 card_max(viewport_min.x + viewport_size.x - kMargin,
                        viewport_min.y + viewport_size.y - kMargin);
  const ImVec2 card_min(card_max.x - card_w, card_max.y - card_h);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 bg_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.surface.WithAlpha(0.92f)));
  const ImU32 border_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.90f)));
  const ImU32 well_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.background.WithAlpha(0.95f)));
  const ImU32 text_col = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.text_secondary.WithAlpha(0.95f)));

  draw_list->AddRectFilled(card_min, card_max, bg_col, 4.0f);
  draw_list->AddRect(card_min, card_max, border_col, 4.0f, 1.0f);

  const ImTextureID tex = (ImTextureID)(intptr_t)sheet.texture();
  const ImU32 image_tint = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(gui::Color{1.0f, 1.0f, 1.0f, 1.0f}));
  float x_cursor = card_min.x + std::floor((card_w - content_w) * 0.5f);
  const float y_base = card_min.y + kPad;

  if (show_1x) {
    const ImVec2 p0(x_cursor, y_base + std::floor((content_h - 16.0f) * 0.5f));
    const ImVec2 p1(p0.x + 16.0f, p0.y + 16.0f);
    draw_list->AddRectFilled(p0, p1, well_col);
    draw_list->AddImage(tex, p0, p1, ImVec2(u0, v0), ImVec2(u1, v1),
                        image_tint);
    draw_list->AddRect(p0, p1, border_col, 0.0f, 1.0f);
    x_cursor += 16.0f + kGap;
  }
  if (show_2x) {
    const ImVec2 p0(x_cursor, y_base);
    const ImVec2 p1(p0.x + 32.0f, p0.y + 32.0f);
    draw_list->AddRectFilled(p0, p1, well_col);
    draw_list->AddImage(tex, p0, p1, ImVec2(u0, v0), ImVec2(u1, v1),
                        image_tint);
    draw_list->AddRect(p0, p1, border_col, 0.0f, 1.0f);
  }

  const ImVec2 label_pos(
      card_min.x + std::floor((card_w - label_size.x) * 0.5f),
      y_base + content_h + 3.0f);
  draw_list->AddText(label_pos, text_col, caption);
}

void DrawActualSizePreviewControls(bool* show_preview, int* preview_scale) {
  if (show_preview == nullptr || preview_scale == nullptr) {
    return;
  }
  ImGui::Checkbox(tr("Actual-size 16x16 preview"), show_preview);
  if (*show_preview) {
    ImGui::SameLine();
    if (ImGui::RadioButton("1x##ActualPreview1x", *preview_scale == 1)) {
      *preview_scale = 1;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("2x##ActualPreview2x", *preview_scale == 2)) {
      *preview_scale = 2;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("Both##ActualPreviewBoth"),
                           *preview_scale == 0)) {
      *preview_scale = 0;
    }
  }
}

void DrawPixelTransparencyGrid(ImDrawList* draw_list, ImVec2 canvas_origin,
                               float canvas_width, float canvas_height) {
  if (draw_list == nullptr || canvas_width <= 0.0f || canvas_height <= 0.0f) {
    return;
  }
  constexpr float kCellSize = 8.0f;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool light_surface = theme.surface.ToHSL().l > 0.5f;
  const gui::Color base_cell = theme.surface;
  const gui::Color alt_cell =
      light_surface ? base_cell.Darker(0.10f) : base_cell.Lighter(0.10f);
  const ImU32 color1 = ImGui::GetColorU32(gui::ConvertColorToImVec4(base_cell));
  const ImU32 color2 = ImGui::GetColorU32(gui::ConvertColorToImVec4(alt_cell));

  const int cols = static_cast<int>(canvas_width / kCellSize) + 1;
  const int rows = static_cast<int>(canvas_height / kCellSize) + 1;
  for (int row = 0; row < rows; ++row) {
    for (int col = 0; col < cols; ++col) {
      const bool is_light = (row + col) % 2 == 0;
      const ImVec2 p_min(canvas_origin.x + col * kCellSize,
                         canvas_origin.y + row * kCellSize);
      const ImVec2 p_max(
          std::min(p_min.x + kCellSize, canvas_origin.x + canvas_width),
          std::min(p_min.y + kCellSize, canvas_origin.y + canvas_height));
      draw_list->AddRectFilled(p_min, p_max, is_light ? color1 : color2);
    }
  }
}

void DrawPixelCursorCrosshair(ImDrawList* draw_list, ImVec2 canvas_origin,
                              ImVec2 canvas_size, ImVec2 cursor_screen,
                              float zoom) {
  if (draw_list == nullptr || zoom <= 0.0f) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 crosshair_color = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.error.WithAlpha(0.39f)));

  const ImVec2 v_start(cursor_screen.x + zoom * 0.5f, canvas_origin.y);
  const ImVec2 v_end(cursor_screen.x + zoom * 0.5f,
                     canvas_origin.y + canvas_size.y);
  draw_list->AddLine(v_start, v_end, crosshair_color, 1.0f);

  const ImVec2 h_start(canvas_origin.x, cursor_screen.y + zoom * 0.5f);
  const ImVec2 h_end(canvas_origin.x + canvas_size.x,
                     cursor_screen.y + zoom * 0.5f);
  draw_list->AddLine(h_start, h_end, crosshair_color, 1.0f);

  const ImVec2 pixel_max(cursor_screen.x + zoom, cursor_screen.y + zoom);
  draw_list->AddRect(cursor_screen, pixel_max,
                     ImGui::GetColorU32(gui::ConvertColorToImVec4(
                         theme.text_primary.WithAlpha(0.78f))),
                     0.0f, 2.0f);
}

void DrawPixelCanvasGrids(ImDrawList* draw_list, ImVec2 canvas_origin,
                          float canvas_width, float canvas_height, float zoom,
                          bool show_pixel_grid, bool show_tile_boundaries) {
  if (draw_list == nullptr || zoom <= 0.0f) {
    return;
  }
  auto draw_lines = [&](float step, ImU32 color, float thickness) {
    for (float x = step; x < canvas_width; x += step) {
      draw_list->AddLine(
          ImVec2(canvas_origin.x + x, canvas_origin.y),
          ImVec2(canvas_origin.x + x, canvas_origin.y + canvas_height), color,
          thickness);
    }
    for (float y = step; y < canvas_height; y += step) {
      draw_list->AddLine(
          ImVec2(canvas_origin.x, canvas_origin.y + y),
          ImVec2(canvas_origin.x + canvas_width, canvas_origin.y + y), color,
          thickness);
    }
  };
  if (show_pixel_grid && zoom >= 6.0f) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    draw_lines(zoom,
               ImGui::GetColorU32(gui::ConvertColorToImVec4(
                   theme.editor_grid.WithAlpha(0.11f))),
               1.0f);
  }
  if (show_tile_boundaries) {
    draw_lines(16.0f * zoom, ImGui::GetColorU32(gui::GetInfoColor()), 1.5f);
  }
}

void DrawPixelTileHighlight(ImDrawList* draw_list, ImVec2 canvas_origin,
                            float zoom, const gfx::Bitmap& sheet,
                            TileHighlight* highlight, uint16_t current_sheet_id,
                            double now_sec, bool reduced_motion,
                            bool show_hover_details) {
  if (draw_list == nullptr || highlight == nullptr || !highlight->active ||
      highlight->sheet_id != current_sheet_id || zoom <= 0.0f) {
    return;
  }
  const double elapsed = now_sec - highlight->start_time;
  if (elapsed > highlight->duration) {
    highlight->Clear();
    return;
  }
  const int tiles_per_row = sheet.width() / 8;
  if (tiles_per_row <= 0) {
    return;
  }
  const uint16_t tile_index = highlight->tile_index;
  const int tile_x = static_cast<int>(tile_index % tiles_per_row);
  const int tile_y = static_cast<int>(tile_index / tiles_per_row);
  const float alpha =
      reduced_motion
          ? 0.42f
          : 0.25f +
                (0.5f + 0.5f * std::sin(static_cast<float>(elapsed) * 6.0f)) *
                    0.35f;
  const ImVec2 min(canvas_origin.x + tile_x * 8 * zoom,
                   canvas_origin.y + tile_y * 8 * zoom);
  const ImVec2 max(canvas_origin.x + (tile_x * 8 + 8) * zoom,
                   canvas_origin.y + (tile_y * 8 + 8) * zoom);
  ImVec4 sel = gui::GetSelectedColor();
  sel.w = alpha;
  const ImU32 fill_color = ImGui::GetColorU32(sel);
  ImVec4 sel_outline = gui::GetSelectedColor();
  sel_outline.w = 0.9f;
  const ImU32 outline_color = ImGui::GetColorU32(sel_outline);
  draw_list->AddRectFilled(min, max, fill_color);
  draw_list->AddRect(min, max, outline_color, 0.0f, 2.0f);

  if (show_hover_details && ImGui::IsMouseHoveringRect(min, max)) {
    ImGui::BeginTooltip();
    {
      gui::ScopedTabularFont tabular_focus;
      ImGui::Text(tr("Focus tile: %d (sheet %02X)"), tile_index,
                  highlight->sheet_id);
    }
    if (!highlight->label.empty()) {
      ImGui::Text("%s", highlight->label.c_str());
    }
    ImGui::EndTooltip();
  }
}

}  // namespace yaze::editor
