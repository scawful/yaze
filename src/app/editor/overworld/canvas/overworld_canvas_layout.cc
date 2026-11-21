#include "app/editor/overworld/canvas/overworld_canvas_layout.h"

#include "app/editor/overworld/canvas/overworld_split_view.h"

namespace yaze::editor {

namespace {

// Far enough left and up that a 4096px block cannot overlap the canvas.
ImVec2 HiddenBlockOrigin() {
  const float away = static_cast<float>(kOverworldWorldBlockPx * 2);
  return ImVec2(-away, -away);
}

}  // namespace

ImVec2 OverworldCanvasLayout::BlockOrigin(int world) const {
  if (!IsUnified()) {
    return ImVec2(0.0f, 0.0f);
  }
  if (!visibility_.IsVisible(world)) {
    return HiddenBlockOrigin();
  }
  constexpr float kStep =
      static_cast<float>(kOverworldWorldBlockPx + kUnifiedOverworldGutterPx);
  const int count = visibility_.Count();
  if (count <= 1) {
    return ImVec2(0.0f, 0.0f);
  }
  if (count == 2) {
    return visibility_.Slot(world) <= 0 ? ImVec2(0.0f, 0.0f)
                                        : ImVec2(kStep, 0.0f);
  }
  switch (world) {
    case 0:
      return ImVec2(0.0f, 0.0f);
    case 1:
      return ImVec2(0.0f, kStep);
    case 2:
      return ImVec2(kStep, 0.0f);
    default:
      return HiddenBlockOrigin();
  }
}

ImVec2 OverworldCanvasLayout::LyraTailOrigin() const {
  const ImVec2 special_origin = BlockOrigin(2);
  return ImVec2(special_origin.x,
                special_origin.y + static_cast<float>(kOverworldMapSizePx * 4));
}

ImVec2 OverworldCanvasLayout::MapOrigin(int map_id) const {
  if (map_id < 0 || map_id >= zelda3::kExpandedMapCount) {
    return ImVec2(0.0f, 0.0f);
  }
  const ImVec2 block = BlockOrigin(WorldForMap(map_id));
  const ImVec2 local = SingleMapOrigin(map_id);
  return ImVec2(block.x + local.x, block.y + local.y);
}

ImVec2 OverworldCanvasLayout::CanvasSize() const {
  if (!IsUnified() || visibility_.Count() <= 1) {
    const float size = static_cast<float>(kOverworldWorldBlockPx);
    return ImVec2(size, size);
  }
  const float width = static_cast<float>(kUnifiedCanvasExtentPx);
  if (visibility_.Count() == 2) {
    return ImVec2(width, static_cast<float>(kOverworldWorldBlockPx));
  }
  return ImVec2(width, width);
}

ImVec2 OverworldCanvasLayout::FitExtent(int current_world,
                                        int displayed_map_count) const {
  if (IsUnified()) {
    return CanvasSize();
  }
  const int world = std::clamp(current_world, 0, kOverworldWorldCount - 1);
  const int world_maps = std::clamp(displayed_map_count - WorldStartMap(world),
                                    1, kOverworldMapsPerWorld);
  const float world_height = static_cast<float>(
      ((world_maps + kOverworldGridCols - 1) / kOverworldGridCols) *
      kOverworldMapSizePx);
  return ImVec2(static_cast<float>(kOverworldWorldBlockPx), world_height);
}

std::optional<OverworldCanvasWorldPoint>
OverworldCanvasLayout::WorldLocalFromCanvas(ImVec2 canvas_point,
                                            int current_world) const {
  if (!std::isfinite(canvas_point.x) || !std::isfinite(canvas_point.y) ||
      canvas_point.x < 0.0f || canvas_point.y < 0.0f) {
    return std::nullopt;
  }

  constexpr float kBlockSize = static_cast<float>(kOverworldWorldBlockPx);
  if (!IsUnified()) {
    if (current_world < 0 || current_world >= kOverworldWorldCount ||
        canvas_point.x >= kBlockSize || canvas_point.y >= kBlockSize) {
      return std::nullopt;
    }
    return OverworldCanvasWorldPoint{current_world, canvas_point};
  }

  const ImVec2 canvas = CanvasSize();
  if (canvas_point.x >= canvas.x || canvas_point.y >= canvas.y) {
    return std::nullopt;
  }
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!visibility_.IsVisible(world)) {
      continue;
    }
    const ImVec2 origin = BlockOrigin(world);
    const float local_x = canvas_point.x - origin.x;
    const float local_y = canvas_point.y - origin.y;
    if (local_x >= 0.0f && local_y >= 0.0f && local_x < kBlockSize &&
        local_y < kBlockSize) {
      return OverworldCanvasWorldPoint{world, ImVec2(local_x, local_y)};
    }
  }
  // Gutter strips, the empty south-east of the 3-world arrangement, or a
  // point that only the hidden world's old slot would have covered.
  return std::nullopt;
}

std::optional<int> OverworldCanvasLayout::MapAt(ImVec2 canvas_point,
                                                int current_world,
                                                int map_count) const {
  const auto world_point = WorldLocalFromCanvas(canvas_point, current_world);
  if (!world_point) {
    return std::nullopt;
  }
  const int map_x =
      static_cast<int>(world_point->local_position.x) / kOverworldMapSizePx;
  const int map_y =
      static_cast<int>(world_point->local_position.y) / kOverworldMapSizePx;
  if (map_x < 0 || map_x >= kOverworldGridCols || map_y < 0 ||
      map_y >= kOverworldGridRows) {
    return std::nullopt;
  }
  const int map_id = MapIdFromLocal(world_point->world, map_x, map_y);
  if (map_id < 0 || map_id >= map_count) {
    return std::nullopt;
  }
  return map_id;
}

float OverworldCanvasLayout::MinZoom(ImVec2 viewport_size, int current_world,
                                     int displayed_map_count,
                                     float single_min_zoom) const {
  if (IsSingleWorld()) {
    return single_min_zoom;
  }
  if (!std::isfinite(viewport_size.x) || !std::isfinite(viewport_size.y) ||
      viewport_size.x <= 0.0f || viewport_size.y <= 0.0f) {
    return kUnifiedOverworldMinZoomFloor;
  }
  const ImVec2 extent = FitExtent(current_world, displayed_map_count);
  const float raw_fit =
      std::min(viewport_size.x / extent.x, viewport_size.y / extent.y);
  return std::clamp(std::min(single_min_zoom, raw_fit),
                    kUnifiedOverworldMinZoomFloor, single_min_zoom);
}

float OverworldCanvasLayout::FitScale(ImVec2 viewport_size, int current_world,
                                      int displayed_map_count,
                                      float max_zoom) const {
  const float min_zoom = MinZoom(viewport_size, current_world,
                                 displayed_map_count, kOverworldMinZoom);
  if (!std::isfinite(viewport_size.x) || !std::isfinite(viewport_size.y) ||
      viewport_size.x <= 0.0f || viewport_size.y <= 0.0f) {
    return min_zoom;
  }
  const ImVec2 extent = FitExtent(current_world, displayed_map_count);
  const float raw_scale =
      std::min(viewport_size.x / extent.x, viewport_size.y / extent.y);
  return std::clamp(raw_scale, min_zoom, max_zoom);
}

namespace {

float ClampSplitZoom(float zoom) {
  if (!std::isfinite(zoom) || zoom <= 0.0f) {
    return 1.0f;
  }
  return std::clamp(zoom, kUnifiedOverworldMinZoomFloor, kOverworldMaxZoom);
}

}  // namespace

OverworldSplitViewState::OverworldSplitViewState() {
  Reset();
}

void OverworldSplitViewState::Reset() {
  panes_[0] = OverworldSplitPaneState{0, 0x00, 1.0f};
  panes_[1] = OverworldSplitPaneState{2, 0x80, 1.0f};
  active_pane_ = OverworldSplitPane::kLeft;
  split_ratio_ = kDefaultSplitViewRatio;
  link_zoom_ = false;
  initialized_ = false;
}

void OverworldSplitViewState::SetSplitRatio(float ratio) {
  if (!std::isfinite(ratio)) {
    split_ratio_ = kDefaultSplitViewRatio;
    return;
  }
  split_ratio_ = std::clamp(ratio, kMinSplitViewRatio, kMaxSplitViewRatio);
}

void OverworldSplitViewState::SetLinkZoom(bool enabled) {
  link_zoom_ = enabled;
  if (enabled) {
    const float active_zoom = ClampSplitZoom(active_state().zoom);
    panes_[0].zoom = active_zoom;
    panes_[1].zoom = active_zoom;
  }
}

void OverworldSplitViewState::SetPaneZoom(OverworldSplitPane p, float zoom) {
  const float clamped = ClampSplitZoom(zoom);
  mutable_pane(p).zoom = clamped;
  if (link_zoom_) {
    mutable_pane(OtherPane(p)).zoom = clamped;
  }
}

bool OverworldSplitViewState::SetPaneWorld(OverworldSplitPane p, int world,
                                           int displayed_map_count) {
  const int safe_count =
      std::clamp(displayed_map_count, 1, zelda3::kExpandedMapCount);
  const int clamped_world = std::clamp(world, 0, kOverworldWorldCount - 1);
  const int world_start = OverworldCanvasLayout::WorldStartMap(clamped_world);
  if (world_start >= safe_count) {
    return false;
  }
  auto& target = mutable_pane(p);
  const int local_index = OverworldCanvasLayout::LocalIndex(target.map_id);
  const int available_in_world =
      std::min(kOverworldMapsPerWorld, safe_count - world_start);
  const int clamped_local = std::clamp(local_index, 0, available_in_world - 1);
  target.world = clamped_world;
  target.map_id = world_start + clamped_local;
  return true;
}

bool OverworldSplitViewState::SetPaneMap(OverworldSplitPane p, int map_id,
                                         int displayed_map_count) {
  const int safe_count =
      std::clamp(displayed_map_count, 1, zelda3::kExpandedMapCount);
  if (map_id < 0 || map_id >= safe_count) {
    return false;
  }
  auto& target = mutable_pane(p);
  target.map_id = map_id;
  target.world = OverworldCanvasLayout::ClampedWorldForMap(map_id);
  return true;
}

void OverworldSplitViewState::Normalize(int displayed_map_count) {
  const int safe_count =
      std::clamp(displayed_map_count, 1, zelda3::kExpandedMapCount);
  for (size_t i = 0; i < panes_.size(); ++i) {
    auto& state = panes_[i];
    state.zoom = ClampSplitZoom(state.zoom);
    const int world = std::clamp(state.world, 0, kOverworldWorldCount - 1);
    const int world_start = OverworldCanvasLayout::WorldStartMap(world);
    if (state.map_id < 0 || state.map_id >= safe_count) {
      if (world_start < safe_count) {
        state.map_id = world_start;
      } else {
        state.map_id = 0;
      }
    }
    state.world = OverworldCanvasLayout::ClampedWorldForMap(state.map_id);
  }
}

void OverworldSplitViewState::ApplyPresetLightSpecial(int displayed_map_count) {
  SetPaneWorld(OverworldSplitPane::kLeft, 0, displayed_map_count);
  SetPaneWorld(OverworldSplitPane::kRight, 2, displayed_map_count);
}

void OverworldSplitViewState::ApplyPresetDarkSpecial(int displayed_map_count) {
  SetPaneWorld(OverworldSplitPane::kLeft, 1, displayed_map_count);
  SetPaneWorld(OverworldSplitPane::kRight, 2, displayed_map_count);
}

std::optional<OverworldSplitPane> OverworldSplitViewState::FindPaneForWorld(
    int world) const {
  const int clamped = std::clamp(world, 0, kOverworldWorldCount - 1);
  if (pane(active_pane_).world == clamped) {
    return active_pane_;
  }
  const OverworldSplitPane other = OtherPane(active_pane_);
  if (pane(other).world == clamped) {
    return other;
  }
  return std::nullopt;
}

void OverworldSplitViewState::InitializeOnFirstEnter(int current_world,
                                                     int current_map,
                                                     int displayed_map_count,
                                                     float current_zoom) {
  if (initialized_) {
    Normalize(displayed_map_count);
    return;
  }
  const int safe_count =
      std::clamp(displayed_map_count, 1, zelda3::kExpandedMapCount);
  const float safe_zoom = ClampSplitZoom(current_zoom);
  panes_[0] = OverworldSplitPaneState{0, 0x00, safe_zoom};
  panes_[1] = OverworldSplitPaneState{2, 0x80, safe_zoom};
  active_pane_ = OverworldSplitPane::kLeft;
  if (current_world == 0 && current_map >= 0 && current_map < safe_count &&
      OverworldCanvasLayout::ClampedWorldForMap(current_map) == 0) {
    SetPaneMap(OverworldSplitPane::kLeft, current_map, safe_count);
    active_pane_ = OverworldSplitPane::kLeft;
  } else if (current_world == 2 && current_map >= 0 &&
             current_map < safe_count &&
             OverworldCanvasLayout::ClampedWorldForMap(current_map) == 2) {
    SetPaneMap(OverworldSplitPane::kRight, current_map, safe_count);
    active_pane_ = OverworldSplitPane::kRight;
  }
  Normalize(safe_count);
  initialized_ = true;
}

}  // namespace yaze::editor
