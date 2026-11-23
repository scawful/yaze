#ifndef YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_CONTROLLER_H_
#define YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_CONTROLLER_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/canvas_annotation.h"

namespace yaze::editor {

enum class AnnotationTool { kSelect, kEllipse, kRect, kFreehand, kArrow, kPin };

// Turns pointer gestures on one canvas into annotation edits. Coordinates are
// in the target's own units (8px room tiles, map pixels, sheet pixels).
//
// The controller holds only the annotation store: it has no access to the
// room, map, sheet or ROM under the marks, so drawing a mark cannot change
// game data, dirty an editor or add a step to an editor's undo history.
class AnnotationCanvasController {
 public:
  void SetStore(core::CanvasAnnotationStore* store);
  core::CanvasAnnotationStore* store() const { return store_; }

  // Marks are clamped to [0, extent]. A new target drops any gesture, pending
  // shape and selection.
  void SetTarget(const core::AnnotationTarget& target, double extent_w,
                 double extent_h);
  const core::AnnotationTarget& target() const { return target_; }

  void set_tool(AnnotationTool tool);
  AnnotationTool tool() const { return tool_; }
  void set_show_closed(bool show) { show_closed_ = show; }
  bool show_closed() const { return show_closed_; }

  // A gesture. `pick_tolerance` is how far, in units, a press may be from a
  // mark and still pick it. `append` adds the finished shape to the selected
  // annotation instead of starting a new one.
  void Press(double x, double y, double pick_tolerance);
  void Drag(double x, double y);
  void Release(double x, double y, bool append = false);
  // Drops the gesture in progress. Returns false when there was none.
  bool CancelGesture();
  bool gesture_active() const { return gesture_ != Gesture::kNone; }

  // The shape being dragged out, for the live preview.
  std::optional<core::AnnotationShape> PreviewShape() const;

  // A finished shape waiting for its note.
  bool has_pending() const { return pending_.has_value(); }
  const core::AnnotationShape* pending() const {
    return pending_ ? &*pending_ : nullptr;
  }
  absl::StatusOr<std::string> CommitPending(std::string note,
                                            core::AnnotationPriority priority,
                                            std::string rom_sha1);
  void DiscardPending();

  // Selection.
  const std::string& selected_id() const { return selected_id_; }
  const core::CanvasAnnotation* Selected() const;
  void Select(std::string id);
  void ClearSelection();
  absl::Status DeleteSelected();
  // While the selected annotation is being dragged, how far to draw it from
  // its stored place.
  core::AnnotationPoint MoveOffset() const;

  // The marks to draw on this target, hidden ones left out.
  std::vector<const core::CanvasAnnotation*> Visible() const;
  // The mark under a point: the smallest one when several overlap.
  const core::CanvasAnnotation* HitTest(double x, double y,
                                        double tolerance) const;

  // Outcome of the last edit, for the status line.
  const absl::Status& last_status() const { return last_status_; }

 private:
  enum class Gesture { kNone, kShape, kMove };

  core::AnnotationPoint Clamp(double x, double y) const;
  double SnapStep() const;
  double MinimumSize() const;
  void FinishShape(bool append);
  void FinishMove();

  core::CanvasAnnotationStore* store_ = nullptr;
  core::AnnotationTarget target_;
  bool has_target_ = false;
  double extent_w_ = 0.0;
  double extent_h_ = 0.0;
  AnnotationTool tool_ = AnnotationTool::kEllipse;
  bool show_closed_ = false;

  Gesture gesture_ = Gesture::kNone;
  core::AnnotationPoint press_;
  core::AnnotationPoint current_;
  std::vector<core::AnnotationPoint> stroke_;

  std::optional<core::AnnotationShape> pending_;
  std::string selected_id_;
  absl::Status last_status_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ANNOTATION_ANNOTATION_CANVAS_CONTROLLER_H_
