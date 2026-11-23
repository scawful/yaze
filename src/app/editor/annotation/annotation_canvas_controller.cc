#include "app/editor/annotation/annotation_canvas_controller.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace yaze::editor {

namespace {

bool IsHidden(const core::CanvasAnnotation& annotation, bool show_closed) {
  return annotation.status == core::AnnotationStatus::kClosed && !show_closed;
}

double SnapTo(double value, double step) {
  return std::round(value / step) * step;
}

}  // namespace

void AnnotationCanvasController::SetStore(core::CanvasAnnotationStore* store) {
  if (store_ == store)
    return;
  store_ = store;
  gesture_ = Gesture::kNone;
  stroke_.clear();
  pending_.reset();
  selected_id_.clear();
  last_status_ = absl::OkStatus();
}

void AnnotationCanvasController::SetTarget(const core::AnnotationTarget& target,
                                           double extent_w, double extent_h) {
  extent_w_ = extent_w;
  extent_h_ = extent_h;
  if (has_target_ && target_ == target)
    return;
  target_ = target;
  has_target_ = true;
  gesture_ = Gesture::kNone;
  stroke_.clear();
  pending_.reset();
  selected_id_.clear();
}

void AnnotationCanvasController::set_tool(AnnotationTool tool) {
  if (tool_ == tool)
    return;
  tool_ = tool;
  gesture_ = Gesture::kNone;
  stroke_.clear();
}

core::AnnotationPoint AnnotationCanvasController::Clamp(double x,
                                                        double y) const {
  return {std::clamp(x, 0.0, std::max(0.0, extent_w_)),
          std::clamp(y, 0.0, std::max(0.0, extent_h_))};
}

double AnnotationCanvasController::SnapStep() const {
  // Rooms keep an eighth of a tile (one screen pixel at 1x); maps and sheets
  // keep whole pixels. Matches core::NormalizeAnnotationShape.
  return target_.kind == core::AnnotationTargetKind::kRoom ? 0.125 : 1.0;
}

double AnnotationCanvasController::MinimumSize() const {
  // Smaller than this in both directions is a stray click, not a mark.
  switch (target_.kind) {
    case core::AnnotationTargetKind::kRoom:
      return 0.5;
    case core::AnnotationTargetKind::kMap:
      return 4.0;
    case core::AnnotationTargetKind::kSheet:
      return 1.0;
  }
  return 1.0;
}

void AnnotationCanvasController::Press(double x, double y,
                                       double pick_tolerance) {
  if (!has_target_ || pending_)
    return;
  press_ = Clamp(x, y);
  current_ = press_;
  stroke_.clear();
  if (tool_ == AnnotationTool::kSelect) {
    const core::CanvasAnnotation* hit = HitTest(x, y, pick_tolerance);
    if (hit == nullptr) {
      selected_id_.clear();
      gesture_ = Gesture::kNone;
      return;
    }
    selected_id_ = hit->id;
    gesture_ = Gesture::kMove;
    return;
  }
  gesture_ = Gesture::kShape;
  stroke_.push_back(press_);
}

void AnnotationCanvasController::Drag(double x, double y) {
  if (gesture_ == Gesture::kNone)
    return;
  current_ = Clamp(x, y);
  if (gesture_ == Gesture::kShape && tool_ == AnnotationTool::kFreehand &&
      !(stroke_.back() == current_)) {
    stroke_.push_back(current_);
  }
}

void AnnotationCanvasController::Release(double x, double y, bool append) {
  if (gesture_ == Gesture::kNone)
    return;
  Drag(x, y);
  // Finish while the gesture is still set: the preview shape and the move
  // offset are both read from it.
  if (gesture_ == Gesture::kMove) {
    FinishMove();
  } else {
    FinishShape(append);
  }
  gesture_ = Gesture::kNone;
  stroke_.clear();
}

bool AnnotationCanvasController::CancelGesture() {
  if (gesture_ == Gesture::kNone)
    return false;
  gesture_ = Gesture::kNone;
  stroke_.clear();
  return true;
}

std::optional<core::AnnotationShape> AnnotationCanvasController::PreviewShape()
    const {
  if (gesture_ != Gesture::kShape)
    return std::nullopt;
  core::AnnotationShape shape;
  switch (tool_) {
    case AnnotationTool::kEllipse:
      shape.type = core::AnnotationShapeType::kEllipse;
      shape.points = {press_, current_};
      break;
    case AnnotationTool::kRect:
      shape.type = core::AnnotationShapeType::kRect;
      shape.points = {press_, current_};
      break;
    case AnnotationTool::kArrow:
      shape.type = core::AnnotationShapeType::kArrow;
      shape.points = {press_, current_};
      break;
    case AnnotationTool::kFreehand:
      shape.type = core::AnnotationShapeType::kPath;
      shape.points = stroke_;
      break;
    case AnnotationTool::kPin:
      shape.type = core::AnnotationShapeType::kMarker;
      shape.points = {current_};
      break;
    case AnnotationTool::kSelect:
      return std::nullopt;
  }
  return shape;
}

void AnnotationCanvasController::FinishShape(bool append) {
  std::optional<core::AnnotationShape> shape = PreviewShape();
  if (!shape)
    return;

  const double width = std::abs(current_.x - press_.x);
  const double height = std::abs(current_.y - press_.y);
  switch (shape->type) {
    case core::AnnotationShapeType::kRect:
    case core::AnnotationShapeType::kEllipse:
      if (width < MinimumSize() || height < MinimumSize())
        return;
      break;
    case core::AnnotationShapeType::kArrow:
      if (std::hypot(width, height) < MinimumSize())
        return;
      break;
    case core::AnnotationShapeType::kPath: {
      const core::AnnotationRect bounds = core::AnnotationShapeBounds(*shape);
      if (shape->points.size() < 2 ||
          std::max(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0) <
              MinimumSize()) {
        return;
      }
      break;
    }
    case core::AnnotationShapeType::kMarker:
      break;
  }
  core::NormalizeAnnotationShape(target_.kind, &*shape);
  if (!core::ValidateAnnotationShape(*shape).ok())
    return;

  if (append && store_ != nullptr) {
    if (const core::CanvasAnnotation* selected = Selected()) {
      core::CanvasAnnotation updated = *selected;
      updated.shapes.push_back(std::move(*shape));
      last_status_ = store_->Update(updated);
      return;
    }
  }
  pending_ = std::move(shape);
}

void AnnotationCanvasController::FinishMove() {
  const core::CanvasAnnotation* selected = Selected();
  if (selected == nullptr || store_ == nullptr)
    return;
  const core::AnnotationPoint offset = MoveOffset();
  if (offset.x == 0.0 && offset.y == 0.0)
    return;
  core::CanvasAnnotation moved = *selected;
  core::TranslateAnnotation(&moved, offset.x, offset.y);
  last_status_ = store_->Update(moved);
}

core::AnnotationPoint AnnotationCanvasController::MoveOffset() const {
  if (gesture_ != Gesture::kMove)
    return {};
  const core::CanvasAnnotation* selected = Selected();
  core::AnnotationRect bounds;
  if (selected == nullptr || !core::AnnotationBounds(*selected, &bounds))
    return {};
  const double step = SnapStep();
  double dx = SnapTo(current_.x - press_.x, step);
  double dy = SnapTo(current_.y - press_.y, step);
  // Keep the whole mark on the canvas.
  dx = std::clamp(dx, std::min(0.0, -bounds.x0),
                  std::max(0.0, extent_w_ - bounds.x1));
  dy = std::clamp(dy, std::min(0.0, -bounds.y0),
                  std::max(0.0, extent_h_ - bounds.y1));
  return {dx, dy};
}

absl::StatusOr<std::string> AnnotationCanvasController::CommitPending(
    std::string note, core::AnnotationPriority priority, std::string rom_sha1) {
  if (!pending_) {
    return absl::FailedPreconditionError("No finished shape to save.");
  }
  if (store_ == nullptr) {
    last_status_ = absl::FailedPreconditionError(
        "Open a project to keep annotations; they are saved next to the "
        "project file.");
    return last_status_;
  }
  core::CanvasAnnotation annotation;
  annotation.target = target_;
  annotation.shapes.push_back(*pending_);
  annotation.note = std::move(note);
  annotation.priority = priority;
  annotation.rom_sha1 = std::move(rom_sha1);
  auto id = store_->Add(std::move(annotation));
  last_status_ = id.status();
  if (!id.ok())
    return id.status();
  pending_.reset();
  selected_id_ = *id;
  return id;
}

void AnnotationCanvasController::DiscardPending() {
  pending_.reset();
}

const core::CanvasAnnotation* AnnotationCanvasController::Selected() const {
  if (store_ == nullptr || selected_id_.empty())
    return nullptr;
  const core::CanvasAnnotation* annotation = store_->Find(selected_id_);
  if (annotation == nullptr || !(annotation->target == target_))
    return nullptr;
  return annotation;
}

void AnnotationCanvasController::Select(std::string id) {
  selected_id_ = std::move(id);
  gesture_ = Gesture::kNone;
  press_ = current_;
}

void AnnotationCanvasController::ClearSelection() {
  selected_id_.clear();
  if (gesture_ == Gesture::kMove)
    gesture_ = Gesture::kNone;
}

absl::Status AnnotationCanvasController::DeleteSelected() {
  if (store_ == nullptr || Selected() == nullptr) {
    return absl::FailedPreconditionError("Select an annotation first.");
  }
  last_status_ = store_->Remove(selected_id_);
  if (last_status_.ok()) {
    selected_id_.clear();
    gesture_ = Gesture::kNone;
  }
  return last_status_;
}

std::vector<const core::CanvasAnnotation*> AnnotationCanvasController::Visible()
    const {
  std::vector<const core::CanvasAnnotation*> visible;
  if (store_ == nullptr || !has_target_)
    return visible;
  for (const core::CanvasAnnotation* annotation : store_->ForTarget(target_)) {
    if (!IsHidden(*annotation, show_closed_))
      visible.push_back(annotation);
  }
  return visible;
}

const core::CanvasAnnotation* AnnotationCanvasController::HitTest(
    double x, double y, double tolerance) const {
  const core::CanvasAnnotation* best = nullptr;
  double best_area = std::numeric_limits<double>::max();
  for (const core::CanvasAnnotation* annotation : Visible()) {
    bool hit = false;
    for (const core::AnnotationShape& shape : annotation->shapes) {
      if (core::AnnotationShapeHitTest(shape, x, y, tolerance, true)) {
        hit = true;
        break;
      }
    }
    core::AnnotationRect bounds;
    if (!hit || !core::AnnotationBounds(*annotation, &bounds))
      continue;
    const double area = (bounds.x1 - bounds.x0) * (bounds.y1 - bounds.y0);
    if (area < best_area) {
      best_area = area;
      best = annotation;
    }
  }
  return best;
}

}  // namespace yaze::editor
