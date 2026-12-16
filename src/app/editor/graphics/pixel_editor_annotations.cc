#include "app/editor/graphics/pixel_editor_panel.h"

#include "imgui/imgui.h"

namespace yaze::editor {

void PixelEditorPanel::SyncAnnotationTarget() {
  const gfx::Bitmap& sheet = DisplaySheet();
  const bool usable = sheet.is_active() && sheet.width() > 0 &&
                      sheet.height() > 0 &&
                      state_->current_sheet_id <= core::kAnnotationMaxSheetId;
  annotation_tool_.Sync(
      usable && project_provider_ ? project_provider_() : nullptr,
      {core::AnnotationTargetKind::kSheet,
       static_cast<int>(state_->current_sheet_id)},
      usable ? sheet.width() : 0, usable ? sheet.height() : 0);
}

void PixelEditorPanel::DrawAnnotationControls() {
  SyncAnnotationTarget();
  const bool was_active = annotation_tool_.active();
  annotation_tool_.DrawControls(/*interactive=*/!HasActiveStroke());
  if (!was_active && annotation_tool_.active()) {
    // Entering the tool ends the pixel gesture: its pointer now belongs to
    // the annotation.
    FinishGesture();
  }
}

bool PixelEditorPanel::DrawAnnotationLayer(float canvas_width,
                                           float canvas_height,
                                           bool canvas_hovered) {
  AnnotationCanvasFrame frame;
  frame.draw_list = ActiveCanvas().draw_list();
  // Clip to the visible canvas area, not the sheet: a label beside a mark at
  // the sheet edge stays readable.
  const ImVec2 window_pos = ImGui::GetWindowPos();
  const ImVec2 window_size = ImGui::GetWindowSize();
  frame.clip_min = window_pos;
  frame.clip_max =
      ImVec2(window_pos.x + window_size.x, window_pos.y + window_size.y);
  frame.origin = ActiveCanvas().zero_point();
  frame.pixels_per_unit = ActiveZoom();
  frame.hovered = canvas_hovered;
  frame.shortcut_focus =
      canvas_hovered ||
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  (void)canvas_width;
  (void)canvas_height;
  return annotation_tool_.DrawCanvas(frame, /*interactive=*/true);
}

}  // namespace yaze::editor
