#include "app/editor/overworld/overworld_editor.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/overworld/canvas/canvas_navigation_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/user_settings.h"
#include "app/gui/canvas/canvas_usage_tracker.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

// View changes are requests: the navigation manager applies them when the
// canvas child begins, so they are safe to call from shortcuts, the toolbar
// or a context menu.

void OverworldEditor::ZoomIn() {
  if (canvas_nav_)
    canvas_nav_->ZoomIn();
}

void OverworldEditor::ZoomOut() {
  if (canvas_nav_)
    canvas_nav_->ZoomOut();
}

void OverworldEditor::ZoomToFit() {
  if (canvas_nav_)
    canvas_nav_->ZoomToFit();
}

void OverworldEditor::ResetOverworldView() {
  if (canvas_nav_)
    canvas_nav_->ResetOverworldView();
}

void OverworldEditor::CenterOverworldView() {
  if (canvas_nav_)
    canvas_nav_->CenterOverworldView();
}

OverworldCanvasLayout OverworldEditor::GetCanvasLayout() const {
  return OverworldCanvasLayout(canvas_layout_mode_, unified_world_visibility_);
}

void OverworldEditor::SuspendCanvasInteraction() {
  FinalizePaintOperation();
  if (tile_painting_) {
    tile_painting_->SuspendCanvasGestures();
  }
  lyra_canvas_.FinishStroke(undo_manager_);
  lyra_canvas_.CancelEntityPlacement();
  item_placement_armed_ = false;
  is_dragging_entity_ = false;
  dragged_entity_ = nullptr;
  dragged_entity_free_movement_ = false;
  drag_item_snapshot_.reset();
  if (canvas_renderer_) {
    canvas_renderer_->CancelEntityDrag();
  }
}

void OverworldEditor::PersistUnifiedWorldVisibility() {
  if (!dependencies_.user_settings) {
    return;
  }
  auto& prefs = dependencies_.user_settings->prefs();
  const int mask = unified_world_visibility_.Mask();
  if (prefs.overworld_unified_world_mask == mask) {
    return;
  }
  prefs.overworld_unified_world_mask = mask;
  const absl::Status status = dependencies_.user_settings->Save();
  if (!status.ok() && dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        tr("Could not save which overworld worlds are visible"),
        ToastType::kWarning);
  }
}

void OverworldEditor::SetUnifiedWorldVisibility(
    OverworldWorldVisibility visibility) {
  visibility = OverworldWorldVisibility::FromMask(visibility.Mask());
  if (visibility == unified_world_visibility_) {
    return;
  }
  if (IsUnifiedCanvas()) {
    SuspendCanvasInteraction();
  }
  unified_world_visibility_ = visibility;
  PersistUnifiedWorldVisibility();
  if (IsUnifiedCanvas() &&
      !visibility.IsVisible(
          OverworldCanvasLayout::ClampedWorldForMap(current_map_))) {
    SwitchToWorldUnified(visibility.FirstVisible());
  }
}

void OverworldEditor::EnsureUnifiedWorldVisible(int world) {
  if (!IsUnifiedCanvas()) {
    return;
  }
  const int clamped = std::clamp(world, 0, kOverworldWorldCount - 1);
  if (unified_world_visibility_.IsVisible(clamped)) {
    return;
  }
  SetUnifiedWorldVisibility(unified_world_visibility_.WithWorld(clamped, true));
}

void OverworldEditor::SetCanvasLayoutMode(OverworldCanvasLayoutMode mode) {
  if (canvas_layout_mode_ == mode) {
    return;
  }
  SuspendCanvasInteraction();

  if (mode == OverworldCanvasLayoutMode::kUnified) {
    pre_unified_scale_ = std::clamp(ow_map_canvas_.global_scale(),
                                    kOverworldMinZoom, kOverworldMaxZoom);
    canvas_layout_mode_ = mode;
    if (!unified_world_visibility_.IsVisible(
            OverworldCanvasLayout::ClampedWorldForMap(current_map_))) {
      SwitchToWorldUnified(unified_world_visibility_.FirstVisible());
    }
    if (canvas_nav_) {
      canvas_nav_->ZoomToFit();
    }
  } else {
    canvas_layout_mode_ = mode;
    const float restore_scale =
        std::clamp(pre_unified_scale_, kOverworldMinZoom, kOverworldMaxZoom);
    ow_map_canvas_.set_global_scale(restore_scale);
    if (canvas_nav_) {
      canvas_nav_->CenterOnMap(current_map_);
    }
  }
}

void OverworldEditor::ScrollToWorldBlock(int world) {
  if (canvas_nav_) {
    canvas_nav_->ScrollToWorldBlock(world);
  }
}

void OverworldEditor::SwitchToWorldUnified(int world) {
  const int clamped_world = std::clamp(world, 0, kOverworldWorldCount - 1);
  EnsureUnifiedWorldVisible(clamped_world);
  const int world_start = OverworldCanvasLayout::WorldStartMap(clamped_world);
  if (world_start >= DisplayedMapCount()) {
    return;
  }
  const int local_map = OverworldCanvasLayout::LocalIndex(current_map_);
  const int maps_remaining = DisplayedMapCount() - world_start;
  const int target_map =
      world_start + std::min(local_map, std::max(0, maps_remaining - 1));
  hovered_map_ = -1;
  if (!current_map_lock_) {
    SelectMapForEditing(target_map, /*respect_pin=*/false);
    NormalizeCurrentSelectionState();
  }
  if (canvas_nav_) {
    canvas_nav_->SuspendHoverFollowUntilMouseMoves();
    canvas_nav_->ScrollToWorldBlock(clamped_world);
  }
}

bool OverworldEditor::ContributeHoverPosToStatusBar(
    StatusBar* status_bar) const {
  if (!status_bar) {
    return false;
  }
  if (!ow_map_canvas_.IsMouseHovering()) {
    status_bar->ClearCustomSegment("Pos");
    return false;
  }
  const auto mouse = ow_map_canvas_.hover_mouse_pos();
  const float scale =
      ow_map_canvas_.global_scale() > 0 ? ow_map_canvas_.global_scale() : 1.0f;
  const auto world_point = GetCanvasLayout().WorldLocalFromCanvas(
      ImVec2(mouse.x / scale, mouse.y / scale), current_world_);
  if (!world_point) {
    status_bar->ClearCustomSegment("Pos");
    return false;
  }
  const int tx = static_cast<int>(world_point->local_position.x / 16.0f) % 32;
  const int ty = static_cast<int>(world_point->local_position.y / 16.0f) % 32;
  status_bar->SetCustomSegment("Pos", absl::StrFormat("(%d, %d)", tx, ty));
  return true;
}

}  // namespace yaze::editor
