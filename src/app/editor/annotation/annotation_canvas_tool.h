#ifndef YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_TOOL_H_
#define YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_TOOL_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/annotation/annotation_canvas_controller.h"
#include "core/canvas_annotation.h"
#include "imgui/imgui.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::editor {

// Where one canvas is on screen this frame, in the annotation target's units.
struct AnnotationCanvasFrame {
  ImDrawList* draw_list = nullptr;
  ImVec2 clip_min;
  ImVec2 clip_max;
  // Screen position of unit (0, 0).
  ImVec2 origin;
  // Screen pixels per unit: 8 * zoom for room tiles, zoom for map and sheet
  // pixels.
  float pixels_per_unit = 1.0f;
  // The pointer is over the canvas and no other item has it.
  bool hovered = false;
  // The canvas may take keys this frame.
  bool shortcut_focus = false;
};

// The Annotate tool and annotation layer for one canvas (dungeon room,
// overworld map or graphics sheet).
//
// The tool only reads the project (for the annotation file path and the ROM
// hash) and writes `annotations.json`. It never touches the room, map, sheet
// or ROM under the marks, and it keeps its own undo history in the shared
// annotation store.
class AnnotationCanvasTool {
 public:
  // Call once per frame before drawing. `extent_*` is the canvas size in the
  // target's units. A project without a file leaves the tool off.
  void Sync(const project::YazeProject* project,
            const core::AnnotationTarget& target, double extent_w,
            double extent_h);
  // Same, with the store given directly (tests).
  void SyncStore(core::CanvasAnnotationStore* store,
                 const core::AnnotationTarget& target, double extent_w,
                 double extent_h);

  // The Annotate and Notes toggles (when `include_toggles` is true), and while
  // annotating the tool row. When `include_toggles` is false and inactive, draws
  // only load errors (using 0 vertical space when healthy and inactive).
  void DrawControls(bool interactive, bool include_toggles = true);
  // Draws the layer and, while annotating, handles the pointer and keys.
  // Returns true while the tool owns canvas input, so the caller skips its
  // own editing for the frame.
  bool DrawCanvas(const AnnotationCanvasFrame& frame, bool interactive);

  // Draws the marks of another target of the same store, with no input. A
  // canvas that shows several targets at once (the overworld shows many maps)
  // uses this for every target except the one being annotated.
  void DrawPassiveTarget(const AnnotationCanvasFrame& frame,
                         const core::AnnotationTarget& target) const;
  // Ids of the targets of `kind` that have at least one mark to draw.
  const std::vector<int>& TargetsWithMarks(core::AnnotationTargetKind kind);

  bool active() const { return active_; }
  void set_active(bool active);
  bool has_store() const { return controller_.store() != nullptr; }
  int OpenAnnotationCount() const;
  // Leaves the tool. Marks stay visible.
  void Stop() { set_active(false); }
  bool layer_visible() const { return layer_visible_; }
  void set_layer_visible(bool visible) { layer_visible_ = visible; }

  AnnotationCanvasController& controller() { return controller_; }
  const AnnotationCanvasController& controller() const { return controller_; }

  // Annotation undo, separate from the editor's own history.
  bool CanUndo() const;
  bool CanRedo() const;
  absl::Status Undo();
  absl::Status Redo();

  // The note box. It opens by itself when a shape is finished.
  bool note_open() const { return note_open_ || note_request_open_; }
  void SetNoteDraft(std::string text, core::AnnotationPriority priority);
  void BeginEditSelectedNote();
  // Saves the draft: a new annotation for a finished shape, or the note and
  // priority of the annotation being edited.
  absl::Status SaveNote();
  void CancelNote();

  // Feedback from the last action, for the status line.
  const std::string& feedback() const { return feedback_; }
  bool feedback_is_error() const { return feedback_is_error_; }

 private:
  void HandleInput(const AnnotationCanvasFrame& frame);
  void DrawLayer(const AnnotationCanvasFrame& frame, bool owns_input);
  void DrawNotePopup(const AnnotationCanvasFrame& frame);
  void DrawNotePopupBody(bool* save_out, bool* cancel_out);
  void DrawSelectionControls();
  void OpenNoteForPending();
  void Report(const absl::Status& status, const char* ok_message);
  absl::Status SetSelectedStatus(core::AnnotationStatus status);
  absl::Status DeleteSelected();

  AnnotationCanvasController controller_;
  const project::YazeProject* project_ = nullptr;
  bool active_ = false;
  bool layer_visible_ = true;
  double last_reload_check_ = 0.0;

  bool note_request_open_ = false;
  bool note_open_ = false;
  std::string note_text_;
  int note_priority_ = 0;
  // Empty while the note belongs to a finished shape that is not saved yet.
  std::string editing_id_;

  std::string feedback_;
  bool feedback_is_error_ = false;

  // Cache for TargetsWithMarks().
  const core::CanvasAnnotationStore* marks_store_ = nullptr;
  uint64_t marks_revision_ = 0;
  core::AnnotationTargetKind marks_kind_ = core::AnnotationTargetKind::kRoom;
  bool marks_show_closed_ = false;
  bool marks_valid_ = false;
  std::vector<int> marks_ids_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_TOOL_H_
