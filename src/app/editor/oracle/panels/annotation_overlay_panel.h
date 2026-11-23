#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_ANNOTATION_OVERLAY_PANEL_H
#define YAZE_APP_EDITOR_ORACLE_PANELS_ANNOTATION_OVERLAY_PANEL_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/canvas_annotation.h"

namespace yaze::editor {

/**
 * @class AnnotationOverlayPanel
 * @brief List view of the project's canvas annotations.
 *
 * Shows every annotation in `annotations.json` next to the project file:
 * marks drawn on a dungeon room, overworld map or graphics sheet with the
 * Annotate tool, and room notes without a shape. The panel reads the same
 * store as the canvases, so both show the same data and share one undo
 * history.
 *
 * Notes from the older `Docs/Dev/Planning/annotations.json` in the code
 * folder are imported once as room notes without a shape. That file is left
 * in place.
 */
class AnnotationOverlayPanel : public WindowContent {
 public:
  std::string GetId() const override { return "oracle.annotations"; }
  std::string GetDisplayName() const override { return "Annotations"; }
  std::string GetIcon() const override { return ICON_MD_NOTES; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  std::string GetWorkflowGroup() const override { return "Planning"; }
  std::string GetWorkflowDescription() const override {
    return "Review notes drawn on rooms, maps and sheets, and agent replies";
  }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }

  void Draw(bool* p_open) override;

  // Draws the panel body for a given store (tests pass their own).
  void DrawForStore(core::CanvasAnnotationStore* store,
                    const absl::Status& legacy_import_status);

  const std::string& selected_id() const { return selected_id_; }
  void Select(std::string id) { selected_id_ = std::move(id); }
  bool show_hover_details() const { return show_hover_details_; }

 private:
  void DrawFilters();
  void DrawList(core::CanvasAnnotationStore* store);
  void DrawDetail(core::CanvasAnnotationStore* store);
  void DrawAddRoomNote(core::CanvasAnnotationStore* store);
  bool PassesFilters(const core::CanvasAnnotation& annotation) const;
  void Report(const absl::Status& status, const char* ok_message);

  std::string selected_id_;
  // The annotation the edit buffers were filled from.
  std::string seeded_id_;
  uint64_t seeded_revision_ = 0;
  std::string edit_note_;
  int edit_priority_ = 0;
  std::string reply_text_;

  int filter_kind_ = 0;  // 0 = all, then room, map, sheet
  int filter_id_ = -1;   // -1 = any
  int filter_status_ =
      0;  // 0 = not closed, 1 = all, then open/addressed/closed
  int filter_priority_ = 0;  // 0 = all, then note, bug, blocker
  std::string search_filter_;
  bool show_hover_details_ = false;

  int new_room_id_ = 0;
  std::string new_room_note_;
  int new_room_priority_ = 0;

  double last_reload_check_ = 0.0;
  std::string feedback_;
  bool feedback_is_error_ = false;
  std::vector<const core::CanvasAnnotation*> rows_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_ANNOTATION_OVERLAY_PANEL_H
