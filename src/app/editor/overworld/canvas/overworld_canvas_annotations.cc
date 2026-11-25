// Annotation layer of the overworld map canvas.
//
// An annotation targets one 512x512 map and stores its shapes in that map's
// pixels. The canvas shows many maps at once, so the Annotate tool has one
// target map (the map where the next mark is drawn) and every other map's
// marks are drawn without input. Nothing here reads or writes map data.

#include <optional>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/gui/core/ui_helpers.h"
#include "core/canvas_annotation.h"
#include "imgui/imgui.h"

namespace yaze::editor {

namespace {

bool AnnotationToolIsIdle(const AnnotationCanvasTool& tool) {
  return !tool.controller().gesture_active() &&
         !tool.controller().has_pending() && !tool.note_open();
}

bool IsAnnotatableMap(int map_id) {
  return map_id >= 0 && map_id <= core::kAnnotationMaxMapId;
}

}  // namespace

void OverworldCanvasRenderer::SyncAnnotationTarget() {
  // The target follows the editor's current map, except while a mark is being
  // drawn or its note is open.
  const int editor_map = editor_->current_map_;
  if (annotation_map_ < 0 || (editor_map != last_editor_map_ &&
                              AnnotationToolIsIdle(annotation_tool_))) {
    annotation_map_ = editor_map;
  }
  last_editor_map_ = editor_map;
  if (!IsAnnotatableMap(annotation_map_))
    annotation_map_ = 0;
  annotation_tool_.Sync(editor_->dependencies_.project,
                        {core::AnnotationTargetKind::kMap, annotation_map_},
                        core::kAnnotationMapPixels, core::kAnnotationMapPixels);
}

void OverworldCanvasRenderer::DrawAnnotationControls() {
  SyncAnnotationTarget();
  annotation_tool_.DrawControls(/*interactive=*/true,
                                /*include_toggles=*/false);
}

bool OverworldCanvasRenderer::DrawAnnotationLayer(
    const gui::CanvasRuntime& canvas_rt, const OverworldCanvasLayout& layout,
    bool allow_input) {
  SyncAnnotationTarget();
  if (canvas_rt.draw_list == nullptr || canvas_rt.scale <= 0.0f)
    return false;

  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 canvas_origin(canvas_rt.canvas_p0.x + canvas_rt.scrolling.x,
                             canvas_rt.canvas_p0.y + canvas_rt.scrolling.y);
  const int displayed_maps = editor_->DisplayedMapCount();

  // A press on another map moves the tool to that map before the press is
  // handled, so a mark always lands on the map under the pointer.
  if (allow_input && annotation_tool_.active() &&
      AnnotationToolIsIdle(annotation_tool_) && canvas_rt.hovered &&
      ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    const ImVec2 canvas_point(
        (io.MousePos.x - canvas_origin.x) / canvas_rt.scale,
        (io.MousePos.y - canvas_origin.y) / canvas_rt.scale);
    const std::optional<int> pressed_map =
        layout.MapAt(canvas_point, editor_->current_world_, displayed_maps);
    if (pressed_map && *pressed_map != annotation_map_ &&
        IsAnnotatableMap(*pressed_map)) {
      annotation_map_ = *pressed_map;
      SyncAnnotationTarget();
    }
  }

  AnnotationCanvasFrame frame;
  frame.draw_list = canvas_rt.draw_list;
  frame.clip_min = canvas_rt.canvas_p0;
  frame.clip_max = ImVec2(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                          canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);
  frame.pixels_per_unit = canvas_rt.scale;
  frame.hovered = canvas_rt.hovered;
  frame.shortcut_focus =
      canvas_rt.hovered ||
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

  const auto map_is_displayed = [&](int map_id) {
    if (!IsAnnotatableMap(map_id) || map_id >= displayed_maps)
      return false;
    return layout.IsUnified() || OverworldCanvasLayout::WorldForMap(map_id) ==
                                     editor_->current_world_;
  };
  const auto origin_of = [&](int map_id) {
    const ImVec2 map_origin = layout.MapOrigin(map_id);
    return ImVec2(canvas_origin.x + map_origin.x * canvas_rt.scale,
                  canvas_origin.y + map_origin.y * canvas_rt.scale);
  };

  // Marks on the other displayed maps.
  for (int map_id :
       annotation_tool_.TargetsWithMarks(core::AnnotationTargetKind::kMap)) {
    if (map_id == annotation_map_ || !map_is_displayed(map_id))
      continue;
    frame.origin = origin_of(map_id);
    annotation_tool_.DrawPassiveTarget(
        frame, {core::AnnotationTargetKind::kMap, map_id});
  }

  if (!map_is_displayed(annotation_map_)) {
    // The target map is in a world that is not on screen. There is nothing to
    // draw on, so the tool keeps the canvas but takes no pointer input.
    return annotation_tool_.active();
  }

  frame.origin = origin_of(annotation_map_);
  if (annotation_tool_.active()) {
    // Show which map the next mark belongs to.
    const ImVec2 max(
        frame.origin.x + core::kAnnotationMapPixels * canvas_rt.scale,
        frame.origin.y + core::kAnnotationMapPixels * canvas_rt.scale);
    canvas_rt.draw_list->PushClipRect(frame.clip_min, frame.clip_max, true);
    canvas_rt.draw_list->AddRect(frame.origin, max,
                                 ImGui::GetColorU32(gui::GetAccentColor()),
                                 0.0f, 2.0f, ImDrawFlags_None);
    canvas_rt.draw_list->PopClipRect();
  }
  return annotation_tool_.DrawCanvas(frame, allow_input);
}

}  // namespace yaze::editor
