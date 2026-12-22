#include "app/editor/overworld/overworld_editor.h"

#include <algorithm>
#include <cmath>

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
  if (bg_active_)
    return bg_navigation_.ZoomIn();
  if (MinishActive()) {
    minish_canvas_.ZoomIn();
    return;
  }
  if (IsSplitView()) {
    ZoomInSplitPane(split_view_.active_pane());
    return;
  }
  if (canvas_nav_)
    canvas_nav_->ZoomIn();
}

void OverworldEditor::ZoomOut() {
  if (bg_active_)
    return bg_navigation_.ZoomOut();
  if (MinishActive()) {
    minish_canvas_.ZoomOut();
    return;
  }
  if (IsSplitView()) {
    ZoomOutSplitPane(split_view_.active_pane());
    return;
  }
  if (canvas_nav_)
    canvas_nav_->ZoomOut();
}

void OverworldEditor::ZoomToFit() {
  if (MinishActive()) {
    minish_fit_ = true;
    return;
  }
  if (IsSplitView()) {
    ZoomFitSplitPane(split_view_.active_pane());
    return;
  }
  if (canvas_nav_)
    canvas_nav_->ZoomToFit();
}

void OverworldEditor::SetZoomScale(float scale) {
  if (bg_active_)
    return bg_navigation_.SetZoomScale(scale);
  if (MinishActive()) {
    minish_canvas_.SetGlobalScale(scale);
    return;
  }
  if (IsSplitView()) {
    SetSplitPaneZoomScale(split_view_.active_pane(), scale);
    return;
  }
  if (canvas_nav_)
    canvas_nav_->SetZoomScale(scale);
}

void OverworldEditor::ResetOverworldView() {
  if (bg_active_)
    return bg_navigation_.ResetOverworldView();
  if (MinishActive()) {
    minish_canvas_.set_scrolling(ImVec2(0, 0));
    minish_canvas_.SetGlobalScale(1.f);
    return;
  }
  if (IsSplitView()) {
    ResetSplitPaneView(split_view_.active_pane());
    return;
  }
  if (canvas_nav_)
    canvas_nav_->ResetOverworldView();
}

void OverworldEditor::CenterOverworldView() {
  if (MinishActive()) {
    minish_fit_ = true;
    return;
  }
  if (IsSplitView()) {
    CenterSplitPane(split_view_.active_pane());
    return;
  }
  if (canvas_nav_)
    canvas_nav_->CenterOverworldView();
}

OverworldCanvasLayout OverworldEditor::GetCanvasLayout() const {
  return OverworldCanvasLayout(canvas_layout_mode_, unified_world_visibility_);
}

gui::Canvas& OverworldEditor::ActiveOverworldCanvas() {
  if (IsSplitView()) {
    return split_pane_canvas(split_view_.active_pane());
  }
  return ow_map_canvas_;
}

const gui::Canvas& OverworldEditor::ActiveOverworldCanvas() const {
  if (IsSplitView()) {
    return split_pane_canvas(split_view_.active_pane());
  }
  return ow_map_canvas_;
}

gui::Canvas& OverworldEditor::HoverOrActiveCanvas() {
  if (IsSplitView()) {
    if (split_left_canvas_.IsMouseHovering()) {
      return split_left_canvas_;
    }
    if (split_right_canvas_.IsMouseHovering()) {
      return split_right_canvas_;
    }
    return split_pane_canvas(split_view_.active_pane());
  }
  return ow_map_canvas_;
}

const gui::Canvas& OverworldEditor::HoverOrActiveCanvas() const {
  if (IsSplitView()) {
    if (split_left_canvas_.IsMouseHovering()) {
      return split_left_canvas_;
    }
    if (split_right_canvas_.IsMouseHovering()) {
      return split_right_canvas_;
    }
    return split_pane_canvas(split_view_.active_pane());
  }
  return ow_map_canvas_;
}

int OverworldEditor::HoverOrActiveWorld() const {
  if (IsSplitView()) {
    if (split_left_canvas_.IsMouseHovering()) {
      return split_view_.PaneWorld(OverworldSplitPane::kLeft);
    }
    if (split_right_canvas_.IsMouseHovering()) {
      return split_view_.PaneWorld(OverworldSplitPane::kRight);
    }
    return split_view_.PaneWorld(split_view_.active_pane());
  }
  return current_world_;
}

CanvasNavigationManager* OverworldEditor::ActiveCanvasNav() const {
  if (IsSplitView()) {
    if (auto* nav = split_pane_nav(split_view_.active_pane())) {
      return nav;
    }
  }
  return canvas_nav_.get();
}

void OverworldEditor::SyncSplitCanvasSettings() {
  const bool grid_enabled = ow_map_canvas_.GetConfig().enable_grid;
  auto sync_grid = [grid_enabled](gui::Canvas& target) {
    auto cfg = target.GetConfig();
    if (cfg.enable_grid != grid_enabled) {
      cfg.enable_grid = grid_enabled;
      target.ApplyConfigSnapshot(cfg);
    }
  };
  sync_grid(split_left_canvas_);
  sync_grid(split_right_canvas_);

  const gui::CanvasUsage usage = (current_mode == EditingMode::MOUSE ||
                                  entity_edit_mode_ != EntityEditMode::NONE)
                                     ? gui::CanvasUsage::kEntityManipulation
                                     : gui::CanvasUsage::kTilePainting;
  split_left_canvas_.SetUsageMode(usage);
  split_right_canvas_.SetUsageMode(usage);
}

void OverworldEditor::ActivateSplitPane(OverworldSplitPane pane) {
  split_view_.SetActivePane(pane);
  if (!IsSplitView()) {
    return;
  }
  const auto& ps = split_view_.pane(pane);
  const int map_id =
      std::clamp(ps.map_id, 0, std::max(0, DisplayedMapCount() - 1));
  if (current_map_ != map_id || current_world_ != ps.world) {
    SelectMapForEditing(map_id, /*respect_pin=*/false);
    if (!overworld_.is_loaded()) {
      const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
      current_map_ = map_id;
      current_world_ = ps.world;
      current_parent_ = split_pane_parents_[idx];
    }
  }
  if (tile_painting_) {
    tile_painting_->SetTargetContext(&split_pane_canvas(pane),
                                     &split_view_.mutable_pane(pane).world,
                                     &split_view_.mutable_pane(pane).map_id,
                                     /*transfer_selection=*/true);
  }
  if (entity_renderer_) {
    entity_renderer_->SetCanvas(&split_pane_canvas(pane));
  }
}

void OverworldEditor::SwitchSplitPaneWorld(OverworldSplitPane pane, int world,
                                           bool center) {
  const int displayed = DisplayedMapCount();
  const int old_world = split_view_.PaneWorld(pane);
  split_view_.SetPaneWorld(pane, world, displayed);
  const int map_id = split_view_.PaneMap(pane);
  const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
  int parent = map_id;
  if (overworld_.is_loaded() && map_id >= 0 &&
      map_id < static_cast<int>(overworld_.overworld_maps().size())) {
    parent = overworld_.overworld_map(map_id)->parent();
  }
  split_pane_parents_[idx] = parent;

  if (IsSplitView() && pane == split_view_.active_pane()) {
    SelectMapForEditing(map_id, /*respect_pin=*/false);
    if (!overworld_.is_loaded()) {
      current_map_ = map_id;
      current_world_ = split_view_.PaneWorld(pane);
      current_parent_ = parent;
    }
  }
  if (center && (old_world != split_view_.PaneWorld(pane) ||
                 pane == split_view_.active_pane())) {
    if (auto* nav = split_pane_nav(pane)) {
      nav->CenterOnMap(map_id);
    }
  }
}

void OverworldEditor::SelectSplitPaneMap(OverworldSplitPane pane, int map_id) {
  const int displayed = DisplayedMapCount();
  split_view_.SetPaneMap(pane, map_id, displayed);
  const int clamped = split_view_.PaneMap(pane);
  const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
  int parent = clamped;
  if (overworld_.is_loaded() && clamped >= 0 &&
      clamped < static_cast<int>(overworld_.overworld_maps().size())) {
    parent = overworld_.overworld_map(clamped)->parent();
  }
  split_pane_parents_[idx] = parent;

  if (IsSplitView() && pane == split_view_.active_pane()) {
    if (current_map_ != clamped ||
        current_world_ != split_view_.PaneWorld(pane)) {
      SelectMapForEditing(clamped, /*respect_pin=*/false);
      if (!overworld_.is_loaded()) {
        current_map_ = clamped;
        current_world_ = split_view_.PaneWorld(pane);
        current_parent_ = parent;
      }
    }
  }
}

void OverworldEditor::ApplySplitPresetLightSpecial() {
  if (!IsSplitView()) {
    SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  }
  const int old_left_world = split_view_.PaneWorld(OverworldSplitPane::kLeft);
  const int old_right_world = split_view_.PaneWorld(OverworldSplitPane::kRight);
  split_view_.ApplyPresetLightSpecial(DisplayedMapCount());
  for (OverworldSplitPane pane :
       {OverworldSplitPane::kLeft, OverworldSplitPane::kRight}) {
    const int map_id = split_view_.PaneMap(pane);
    const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
    int parent = map_id;
    if (overworld_.is_loaded() && map_id >= 0 &&
        map_id < static_cast<int>(overworld_.overworld_maps().size())) {
      parent = overworld_.overworld_map(map_id)->parent();
    }
    split_pane_parents_[idx] = parent;
  }
  if (old_left_world != split_view_.PaneWorld(OverworldSplitPane::kLeft)) {
    if (auto* nav = split_pane_nav(OverworldSplitPane::kLeft)) {
      nav->CenterOnMap(split_view_.PaneMap(OverworldSplitPane::kLeft));
    }
  }
  if (old_right_world != split_view_.PaneWorld(OverworldSplitPane::kRight)) {
    if (auto* nav = split_pane_nav(OverworldSplitPane::kRight)) {
      nav->CenterOnMap(split_view_.PaneMap(OverworldSplitPane::kRight));
    }
  }
  ActivateSplitPane(split_view_.active_pane());
}

void OverworldEditor::ApplySplitPresetDarkSpecial() {
  if (!IsSplitView()) {
    SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  }
  const int old_left_world = split_view_.PaneWorld(OverworldSplitPane::kLeft);
  const int old_right_world = split_view_.PaneWorld(OverworldSplitPane::kRight);
  split_view_.ApplyPresetDarkSpecial(DisplayedMapCount());
  for (OverworldSplitPane pane :
       {OverworldSplitPane::kLeft, OverworldSplitPane::kRight}) {
    const int map_id = split_view_.PaneMap(pane);
    const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
    int parent = map_id;
    if (overworld_.is_loaded() && map_id >= 0 &&
        map_id < static_cast<int>(overworld_.overworld_maps().size())) {
      parent = overworld_.overworld_map(map_id)->parent();
    }
    split_pane_parents_[idx] = parent;
  }
  if (old_left_world != split_view_.PaneWorld(OverworldSplitPane::kLeft)) {
    if (auto* nav = split_pane_nav(OverworldSplitPane::kLeft)) {
      nav->CenterOnMap(split_view_.PaneMap(OverworldSplitPane::kLeft));
    }
  }
  if (old_right_world != split_view_.PaneWorld(OverworldSplitPane::kRight)) {
    if (auto* nav = split_pane_nav(OverworldSplitPane::kRight)) {
      nav->CenterOnMap(split_view_.PaneMap(OverworldSplitPane::kRight));
    }
  }
  ActivateSplitPane(split_view_.active_pane());
}

void OverworldEditor::SetSplitLinkZoom(bool enabled) {
  split_view_.SetLinkZoom(enabled);
  if (enabled) {
    SyncSplitZoomFromPane(split_view_.active_pane());
  }
}

void OverworldEditor::SyncSplitZoomFromPane(OverworldSplitPane source_pane) {
  if (syncing_split_zoom_) {
    return;
  }
  syncing_split_zoom_ = true;
  const float scale =
      std::clamp(split_pane_canvas(source_pane).global_scale(),
                 kUnifiedOverworldMinZoomFloor, kOverworldMaxZoom);
  split_view_.SetPaneZoom(source_pane, scale);
  if (split_view_.link_zoom()) {
    const auto other = OverworldSplitViewState::OtherPane(source_pane);
    if (auto* other_nav = split_pane_nav(other)) {
      other_nav->SetZoomScale(scale);
    } else {
      split_pane_canvas(other).set_global_scale(scale);
    }
  }
  syncing_split_zoom_ = false;
}

void OverworldEditor::ZoomInSplitPane(OverworldSplitPane pane) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->ZoomIn();
  }
  SyncSplitZoomFromPane(pane);
}

void OverworldEditor::ZoomOutSplitPane(OverworldSplitPane pane) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->ZoomOut();
  }
  SyncSplitZoomFromPane(pane);
}

void OverworldEditor::ZoomFitSplitPane(OverworldSplitPane pane) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->ZoomToFit();
  }
  SyncSplitZoomFromPane(pane);
}

void OverworldEditor::SetSplitPaneZoomScale(OverworldSplitPane pane,
                                            float scale) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->SetZoomScale(scale);
  }
  SyncSplitZoomFromPane(pane);
}

void OverworldEditor::ResetSplitPaneView(OverworldSplitPane pane) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->ResetOverworldView();
  }
  SyncSplitZoomFromPane(pane);
}

void OverworldEditor::CenterSplitPane(OverworldSplitPane pane) {
  if (auto* nav = split_pane_nav(pane)) {
    nav->CenterOverworldView();
  }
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
    canvas_renderer_->ResetSplitGestureRouting();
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
  const OverworldCanvasLayout old_layout = GetCanvasLayout();
  const int active_world =
      OverworldCanvasLayout::ClampedWorldForMap(current_map_);
  if (IsUnifiedCanvas()) {
    SuspendCanvasInteraction();
  }
  unified_world_visibility_ = visibility;
  PersistUnifiedWorldVisibility();
  if (!IsUnifiedCanvas()) {
    return;
  }
  const OverworldCanvasLayout new_layout = GetCanvasLayout();
  const bool in_overview_fit =
      ow_map_canvas_.global_scale() < kOverworldMinZoom;
  if (!visibility.IsVisible(active_world)) {
    SwitchToWorldUnified(visibility.FirstVisible());
    if (canvas_nav_) {
      if (in_overview_fit) {
        canvas_nav_->ZoomToFit();
      } else {
        canvas_nav_->CenterOnMap(current_map_);
      }
    }
  } else if (canvas_nav_) {
    const ImVec2 old_origin = old_layout.BlockOrigin(active_world);
    const ImVec2 new_origin = new_layout.BlockOrigin(active_world);
    const bool layout_changed =
        old_layout.CanvasSize().x != new_layout.CanvasSize().x ||
        old_layout.CanvasSize().y != new_layout.CanvasSize().y ||
        old_origin.x != new_origin.x || old_origin.y != new_origin.y;
    if (layout_changed) {
      if (in_overview_fit) {
        canvas_nav_->ZoomToFit();
      } else {
        canvas_nav_->CenterOnMap(current_map_);
      }
    }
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
  const auto old_mode = canvas_layout_mode_;
  SuspendCanvasInteraction();

  if (old_mode == OverworldCanvasLayoutMode::kUnified &&
      ow_map_canvas_.global_scale() < kOverworldMinZoom) {
    const float restore_scale =
        std::clamp(pre_unified_scale_, kOverworldMinZoom, kOverworldMaxZoom);
    ow_map_canvas_.set_global_scale(restore_scale);
  }

  if (mode == OverworldCanvasLayoutMode::kUnified) {
    const float active_scale =
        old_mode == OverworldCanvasLayoutMode::kSplitView
            ? split_pane_canvas(split_view_.active_pane()).global_scale()
            : ow_map_canvas_.global_scale();
    pre_unified_scale_ =
        std::clamp(active_scale, kOverworldMinZoom, kOverworldMaxZoom);
    ow_map_canvas_.set_global_scale(pre_unified_scale_);

    if (old_mode == OverworldCanvasLayoutMode::kSplitView) {
      const int active_map = split_view_.active_state().map_id;
      if (tile_painting_) {
        tile_painting_->SetTargetContext(&ow_map_canvas_, &current_world_,
                                         &current_map_,
                                         /*transfer_selection=*/true);
      }
      if (entity_renderer_) {
        entity_renderer_->SetCanvas(&ow_map_canvas_);
      }
      canvas_layout_mode_ = mode;
      SelectMapForEditing(active_map, /*respect_pin=*/false);
    } else {
      canvas_layout_mode_ = mode;
    }

    if (!unified_world_visibility_.IsVisible(
            OverworldCanvasLayout::ClampedWorldForMap(current_map_))) {
      SwitchToWorldUnified(unified_world_visibility_.FirstVisible());
    }
    if (canvas_nav_) {
      canvas_nav_->CenterOnMap(current_map_);
    }
  } else if (mode == OverworldCanvasLayoutMode::kSplitView) {
    const int displayed = DisplayedMapCount();
    const bool first_enter = !split_view_.initialized();
    const float seed_zoom = std::clamp(ow_map_canvas_.global_scale(),
                                       kOverworldMinZoom, kOverworldMaxZoom);
    split_view_.InitializeOnFirstEnter(current_world_, current_map_, displayed,
                                       seed_zoom);
    split_view_.Normalize(displayed);
    canvas_layout_mode_ = mode;
    for (OverworldSplitPane pane :
         {OverworldSplitPane::kLeft, OverworldSplitPane::kRight}) {
      const int map_id = split_view_.PaneMap(pane);
      const size_t idx = pane == OverworldSplitPane::kLeft ? 0u : 1u;
      int parent = map_id;
      if (overworld_.is_loaded() && map_id >= 0 &&
          map_id < static_cast<int>(overworld_.overworld_maps().size())) {
        parent = overworld_.overworld_map(map_id)->parent();
      }
      split_pane_parents_[idx] = parent;
    }
    split_pane_hovered_maps_ = {{-1, -1}};
    SyncSplitCanvasSettings();
    if (first_enter) {
      split_left_canvas_.set_global_scale(
          split_view_.PaneZoom(OverworldSplitPane::kLeft));
      split_right_canvas_.set_global_scale(
          split_view_.PaneZoom(OverworldSplitPane::kRight));
      if (split_left_nav_) {
        split_left_nav_->CenterOnMap(
            split_view_.PaneMap(OverworldSplitPane::kLeft));
      }
      if (split_right_nav_) {
        split_right_nav_->CenterOnMap(
            split_view_.PaneMap(OverworldSplitPane::kRight));
      }
    }
    ActivateSplitPane(split_view_.active_pane());
  } else {
    float restore_scale =
        std::clamp(pre_unified_scale_, kOverworldMinZoom, kOverworldMaxZoom);
    int target_map = current_map_;
    if (old_mode == OverworldCanvasLayoutMode::kSplitView) {
      restore_scale = std::clamp(
          split_pane_canvas(split_view_.active_pane()).global_scale(),
          kOverworldMinZoom, kOverworldMaxZoom);
      target_map = split_view_.active_state().map_id;
    }
    canvas_layout_mode_ = mode;
    ow_map_canvas_.set_global_scale(restore_scale);
    if (tile_painting_) {
      tile_painting_->SetTargetContext(&ow_map_canvas_, &current_world_,
                                       &current_map_,
                                       /*transfer_selection=*/true);
    }
    if (entity_renderer_) {
      entity_renderer_->SetCanvas(&ow_map_canvas_);
    }
    if (old_mode == OverworldCanvasLayoutMode::kSplitView) {
      SelectMapForEditing(target_map, /*respect_pin=*/false);
    }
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
  const auto& canvas = HoverOrActiveCanvas();
  if (!canvas.IsMouseHovering()) {
    status_bar->ClearCustomSegment("Pos");
    return false;
  }
  const auto mouse = canvas.hover_mouse_pos();
  const float scale = canvas.global_scale() > 0 ? canvas.global_scale() : 1.0f;
  OverworldCanvasLayout layout = GetCanvasLayout();
  if (layout.IsSplitView()) {
    layout = OverworldCanvasLayout(OverworldCanvasLayoutMode::kSingleWorld,
                                   unified_world_visibility_);
  }
  const auto world_point = layout.WorldLocalFromCanvas(
      ImVec2(mouse.x / scale, mouse.y / scale), HoverOrActiveWorld());
  if (!world_point) {
    status_bar->ClearCustomSegment("Pos");
    return false;
  }
  const int tx =
      static_cast<int>(std::floor(world_point->local_position.x / 16.0f)) % 32;
  const int ty =
      static_cast<int>(std::floor(world_point->local_position.y / 16.0f)) % 32;
  status_bar->SetCustomSegment("Pos", absl::StrFormat("(%d, %d)", tx, ty));
  return true;
}

}  // namespace yaze::editor
