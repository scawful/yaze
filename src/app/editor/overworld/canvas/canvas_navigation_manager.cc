// imgui_internal.h (InnerRect) requires the math operators.
#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/editor/overworld/canvas/canvas_navigation_manager.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/overworld_map_status.h"
#include "app/editor/overworld/pencil_link.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/platform_keys.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::editor {

// =============================================================================
// Anonymous helpers (moved from overworld_editor.cc)
// =============================================================================

namespace {

OverworldCanvasLayout LayoutFor(const CanvasNavigationCallbacks& callbacks) {
  return callbacks.canvas_layout ? callbacks.canvas_layout()
                                 : OverworldCanvasLayout();
}

int DisplayedMapCount(const CanvasNavigationContext& ctx,
                      const CanvasNavigationCallbacks& callbacks) {
  return callbacks.displayed_map_count
             ? callbacks.displayed_map_count()
             : (ctx.overworld ? ctx.overworld->inspected_map_count()
                              : zelda3::kNumOverworldMaps);
}

bool IsProjectTerrainMap(const CanvasNavigationCallbacks& callbacks,
                         int map_id) {
  return callbacks.is_project_terrain_map &&
         callbacks.is_project_terrain_map(map_id);
}

std::optional<int> MapFromCanvasPosition(
    const CanvasNavigationContext& ctx,
    const CanvasNavigationCallbacks& callbacks, ImVec2 scaled_position) {
  if (!ctx.ow_map_canvas || !ctx.overworld || !ctx.current_world) {
    return std::nullopt;
  }
  // Use the same bounds and scale validation as right-click targeting. Integer
  // truncation previously mapped small negative positions onto screen zero.
  const auto target = ResolveOverworldContextTarget(
      LayoutFor(callbacks), *ctx.current_world, 0, scaled_position,
      ImVec2(0, 0), ImVec2(0, 0), ctx.ow_map_canvas->global_scale(),
      DisplayedMapCount(ctx, callbacks));
  if (!target || (!IsProjectTerrainMap(callbacks, target->map_id) &&
                  !ctx.overworld->overworld_map(target->map_id))) {
    return std::nullopt;
  }
  return target->map_id;
}

void SetHoveredMap(const CanvasNavigationContext& ctx, int map_id) {
  if (ctx.hovered_map) {
    *ctx.hovered_map = map_id;
  }
}

struct AreaFootprint {
  int parent_id = -1;
  int x = 0;
  int y = 0;
  int width = kOverworldMapSize;
  int height = kOverworldMapSize;
};

AreaFootprint ResolveAreaFootprint(const CanvasNavigationContext& ctx,
                                   const CanvasNavigationCallbacks& callbacks,
                                   const OverworldCanvasLayout& layout,
                                   int map_id) {
  AreaFootprint result;
  if (map_id < 0) {
    return result;
  }
  constexpr int kLargeMapSize = kOverworldMapSize * 2;
  if (IsProjectTerrainMap(callbacks, map_id) || !ctx.overworld ||
      !ctx.overworld->overworld_map(map_id)) {
    const ImVec2 origin = layout.MapOrigin(map_id);
    result.parent_id = map_id;
    result.x = static_cast<int>(origin.x);
    result.y = static_cast<int>(origin.y);
    return result;
  }

  const auto* map = ctx.overworld->overworld_map(map_id);
  const int parent_id = map->parent() >= 0 ? map->parent() : map_id;
  const bool use_v3_area_sizes =
      ctx.rom != nullptr &&
      zelda3::OverworldVersionHelper::SupportsAreaEnum(
          zelda3::OverworldVersionHelper::GetVersion(*ctx.rom));

  if (use_v3_area_sizes) {
    using zelda3::AreaSizeEnum;
    const ImVec2 parent_origin = layout.MapOrigin(parent_id);
    result.parent_id = parent_id;
    result.x = static_cast<int>(parent_origin.x);
    result.y = static_cast<int>(parent_origin.y);
    switch (map->area_size()) {
      case AreaSizeEnum::LargeArea:
        result.width = kLargeMapSize;
        result.height = kLargeMapSize;
        break;
      case AreaSizeEnum::WideArea:
        result.width = kLargeMapSize;
        result.height = kOverworldMapSize;
        break;
      case AreaSizeEnum::TallArea:
        result.width = kOverworldMapSize;
        result.height = kLargeMapSize;
        break;
      case AreaSizeEnum::SmallArea:
      default:
        break;
    }
    return result;
  }

  if (map->is_large_map() || map->large_index() != 0) {
    const ImVec2 parent_origin = layout.MapOrigin(parent_id);
    result.parent_id = parent_id;
    result.x = static_cast<int>(parent_origin.x);
    result.y = static_cast<int>(parent_origin.y);
    result.width = kLargeMapSize;
    result.height = kLargeMapSize;
    return result;
  }

  const ImVec2 origin = layout.MapOrigin(map_id);
  result.parent_id = map_id;
  result.x = static_cast<int>(origin.x);
  result.y = static_cast<int>(origin.y);
  return result;
}

void DrawHoveredAreaHighlight(gui::Canvas& canvas, const AreaFootprint& hovered,
                              const AreaFootprint& selected) {
  if (hovered.parent_id < 0 || hovered.parent_id == selected.parent_id) {
    return;
  }
  const ImVec4 color = HoverMapHighlightColor();
  canvas.DrawOutlineWithColor(hovered.x, hovered.y, hovered.width,
                              hovered.height, color);
  canvas.DrawOutlineWithColor(hovered.x + 1, hovered.y + 1, hovered.width - 2,
                              hovered.height - 2, color);
}

std::string PropertiesWindowChain() {
  ImGuiContext* imgui = ImGui::GetCurrentContext();
  if (!imgui || !imgui->NavWindow) {
    return {};
  }
  std::string chain;
  for (ImGuiWindow* window = imgui->NavWindow; window;
       window = window->ParentWindow) {
    if (!window->Name) {
      continue;
    }
    if (!chain.empty()) {
      chain.push_back('\n');
    }
    chain += window->Name;
  }
  return chain;
}

bool PropertiesUiFocused() {
  if (!ImGui::GetCurrentContext()) {
    return false;
  }
  const ImGuiIO& io = ImGui::GetIO();
  return PropertiesSurfaceIsFocused(
      io.WantTextInput, ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup),
      PropertiesWindowChain());
}

void SelectMapFallback(const CanvasNavigationContext& ctx,
                       const CanvasNavigationCallbacks& callbacks, int map_id,
                       bool respect_pin) {
  if (!ctx.current_map || !ctx.current_world || !ctx.current_parent ||
      !ctx.current_map_lock || !ctx.overworld) {
    return;
  }
  if (respect_pin && *ctx.current_map_lock) {
    return;
  }
  if (map_id < 0 || map_id >= DisplayedMapCount(ctx, callbacks)) {
    return;
  }
  const auto* map = ctx.overworld->overworld_map(map_id);
  const bool project_terrain = IsProjectTerrainMap(callbacks, map_id);
  if (!project_terrain && !map) {
    return;
  }
  *ctx.current_map = map_id;
  *ctx.current_world = OverworldCanvasLayout::ClampedWorldForMap(map_id);
  *ctx.current_parent = project_terrain ? map_id : map->parent();
  if (project_terrain) {
    return;
  }
  ctx.overworld->set_current_map(map_id);
  ctx.overworld->set_current_world(*ctx.current_world);
}

void SelectMapForEditing(const CanvasNavigationContext& ctx,
                         const CanvasNavigationCallbacks& callbacks, int map_id,
                         bool respect_pin) {
  if (callbacks.select_map_for_editing) {
    callbacks.select_map_for_editing(map_id, respect_pin);
    return;
  }
  SelectMapFallback(ctx, callbacks, map_id, respect_pin);
}

}  // namespace

// =============================================================================
// Initialization
// =============================================================================

void CanvasNavigationManager::Initialize(
    const CanvasNavigationContext& context,
    const CanvasNavigationCallbacks& callbacks) {
  ctx_ = context;
  callbacks_ = callbacks;
  // CanvasNavigationManager owns Overworld wheel zoom (detent-snapped,
  // cursor-anchored) so Canvas::DrawBackground must not double-zoom it.
  if (ctx_.ow_map_canvas) {
    ctx_.ow_map_canvas->SetWheelZoomEnabled(false);
  }
}

// =============================================================================
// Map Detection and Loading
// =============================================================================

std::optional<int> CanvasNavigationManager::TrackMapAtCanvasPosition(
    ImVec2 scaled_position) {
  const auto hovered_map =
      MapFromCanvasPosition(ctx_, callbacks_, scaled_position);
  SetHoveredMap(ctx_, hovered_map.value_or(-1));
  if (hover_follow_suspended_at_) {
    const ImVec2 mouse =
        ImGui::GetCurrentContext() ? ImGui::GetIO().MousePos : ImVec2(0, 0);
    if (mouse.x == hover_follow_suspended_at_->x &&
        mouse.y == hover_follow_suspended_at_->y) {
      return hovered_map;
    }
    hover_follow_suspended_at_.reset();
  }
  // Hover highlights only. The pin still blocks respect_pin callers, and a
  // focused properties panel is an extra stop so an open editor cannot be
  // retargeted by a cursor that is still over the canvas.
  if (hovered_map && HoverMayReplaceEditedMap(PropertiesUiFocused()) &&
      ctx_.current_map && ctx_.current_map_lock && !*ctx_.current_map_lock &&
      *ctx_.current_map != *hovered_map &&
      !(ctx_.is_dragging_entity && *ctx_.is_dragging_entity)) {
    SelectMapForEditing(ctx_, callbacks_, *hovered_map, /*respect_pin=*/true);
  }
  return hovered_map;
}

void CanvasNavigationManager::DrawSelectedMapOutline(
    const OverworldCanvasLayout& layout) const {
  if (!ctx_.ow_map_canvas || !ctx_.ow_map_canvas->draw_list() ||
      !ctx_.overworld || !ctx_.current_map || !ctx_.current_world) {
    return;
  }
  const int current_map = *ctx_.current_map;
  if (current_map < 0 || current_map >= DisplayedMapCount(ctx_, callbacks_)) {
    return;
  }
  const int map_world = OverworldCanvasLayout::WorldForMap(current_map);
  const bool visible = layout.IsUnified() ? layout.IsWorldVisible(map_world)
                                          : (map_world == *ctx_.current_world);
  if (!visible) {
    return;
  }
  const bool project_terrain = IsProjectTerrainMap(callbacks_, current_map);
  if (!project_terrain && !ctx_.overworld->overworld_map(current_map)) {
    return;
  }
  const AreaFootprint selected_footprint =
      ResolveAreaFootprint(ctx_, callbacks_, layout, current_map);
  ctx_.ow_map_canvas->DrawOutline(selected_footprint.x, selected_footprint.y,
                                  selected_footprint.width,
                                  selected_footprint.height);
}

absl::Status CanvasNavigationManager::CheckForCurrentMap() {
  if (!ctx_.ow_map_canvas || !ctx_.overworld || !ctx_.rom ||
      !ctx_.current_map || !ctx_.current_world || !ctx_.current_parent ||
      !ctx_.current_map_lock || !ctx_.maps_bmp || !ctx_.current_mode) {
    return absl::OkStatus();
  }

  const OverworldCanvasLayout layout = LayoutFor(callbacks_);

  // Leave / no-hover must clear preview state so status falls back to selection,
  // while keeping the selected map outline visible across inactive split panes,
  // Unified gutters, and pointer exits onto sidebars or toolbars.
  if (!ctx_.ow_map_canvas->IsMouseHovering()) {
    SetHoveredMap(ctx_, -1);
    DrawSelectedMapOutline(layout);
    return absl::OkStatus();
  }

  const auto hovered_map =
      TrackMapAtCanvasPosition(ctx_.ow_map_canvas->hover_mouse_pos());
  if (!hovered_map.has_value()) {
    SetHoveredMap(ctx_, -1);
    DrawSelectedMapOutline(layout);
    return absl::OkStatus();
  }
  SetHoveredMap(ctx_, *hovered_map);

  const AreaFootprint selected_footprint =
      (ctx_.current_map && *ctx_.current_map >= 0)
          ? ResolveAreaFootprint(ctx_, callbacks_, layout, *ctx_.current_map)
          : AreaFootprint{};
  const AreaFootprint hovered_footprint =
      ResolveAreaFootprint(ctx_, callbacks_, layout, *hovered_map);

  // Lightweight hover identity near the cursor only when hovering a different
  // logical area (never spam a tooltip across quadrants of the selected area).
  if (ctx_.current_map &&
      hovered_footprint.parent_id != selected_footprint.parent_id &&
      ctx_.ow_map_canvas && ctx_.ow_map_canvas->IsMouseHovering()) {
    ImGui::SetTooltip(
        "%s", FormatOverworldMapStatusSegment(*ctx_.current_map, *hovered_map)
                  .c_str());
  }

  // Hover builds and highlights. It does not change the edited map.
  const bool hovered_project_terrain =
      IsProjectTerrainMap(callbacks_, *hovered_map);
  const auto* hovered_model = ctx_.overworld->overworld_map(*hovered_map);
  bool should_build = false;
  if (*hovered_map != last_hovered_map_) {
    last_hovered_map_ = *hovered_map;
    hover_time_ = 0.0f;
    should_build = hovered_model && hovered_model->is_built();
  } else {
    hover_time_ += ImGui::GetIO().DeltaTime;
    should_build = (hover_time_ >= kHoverBuildDelay) ||
                   ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                   ImGui::IsMouseClicked(ImGuiMouseButton_Right);
  }

  if (!hovered_project_terrain && hovered_model && should_build) {
    RETURN_IF_ERROR(ctx_.overworld->EnsureMapBuilt(*hovered_map));
  }

  if (!hovered_project_terrain && hover_time_ >= kPreloadStartDelay &&
      preload_queue_.empty()) {
    QueueAdjacentMapsForPreload(*hovered_map);
  }

  ProcessPreloadQueue();

  const int current_highlighted_map = *ctx_.current_map;
  if (current_highlighted_map < 0 ||
      current_highlighted_map >= DisplayedMapCount(ctx_, callbacks_)) {
    return absl::OkStatus();
  }
  if (IsProjectTerrainMap(callbacks_, current_highlighted_map)) {
    ctx_.ow_map_canvas->DrawOutline(selected_footprint.x, selected_footprint.y,
                                    selected_footprint.width,
                                    selected_footprint.height);
    DrawHoveredAreaHighlight(*ctx_.ow_map_canvas, hovered_footprint,
                             selected_footprint);
    if (!hovered_project_terrain && callbacks_.ensure_map_texture) {
      callbacks_.ensure_map_texture(*hovered_map);
    }
    return absl::OkStatus();
  }
  if (!ctx_.overworld->overworld_map(current_highlighted_map)) {
    return absl::OkStatus();
  }

  ctx_.ow_map_canvas->DrawOutline(selected_footprint.x, selected_footprint.y,
                                  selected_footprint.width,
                                  selected_footprint.height);

  DrawHoveredAreaHighlight(*ctx_.ow_map_canvas, hovered_footprint,
                           selected_footprint);

  // Ensure current map has texture created for rendering
  if (callbacks_.ensure_map_texture) {
    callbacks_.ensure_map_texture(*ctx_.current_map);
    if (!hovered_project_terrain && *hovered_map != *ctx_.current_map) {
      callbacks_.ensure_map_texture(*hovered_map);
    }
  }

  if ((*ctx_.maps_bmp)[*ctx_.current_map].modified()) {
    if (callbacks_.refresh_overworld_map) {
      callbacks_.refresh_overworld_map();
    }
    if (callbacks_.refresh_tile16_blockset) {
      RETURN_IF_ERROR(callbacks_.refresh_tile16_blockset());
    }

    // Ensure tile16 blockset is fully updated before rendering
    if (ctx_.tile16_blockset && ctx_.tile16_blockset->atlas.is_active()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &ctx_.tile16_blockset->atlas);
    }

    // Update map texture with the traditional direct update approach
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE,
        &(*ctx_.maps_bmp)[*ctx_.current_map]);
    (*ctx_.maps_bmp)[*ctx_.current_map].set_modified(false);
  }

  return absl::OkStatus();
}

// =============================================================================
// Map Interaction
// =============================================================================

bool IsMapSelectClick(const MapClickInput& input) {
  switch (input.mode) {
    case EditingMode::DRAW_TILE:
    case EditingMode::FILL_TILE:
      return input.right_clicked && !input.shift;
    case EditingMode::MOUSE:
      return input.left_released && input.left_press_owned &&
             !input.left_dragged && !input.entity_hovered;
  }
  return false;
}

std::optional<int> CanvasNavigationManager::MapUnderCursor() const {
  if (!ctx_.ow_map_canvas) {
    return std::nullopt;
  }
  if (ctx_.hovered_map && *ctx_.hovered_map >= 0 &&
      *ctx_.hovered_map < DisplayedMapCount(ctx_, callbacks_) &&
      (IsProjectTerrainMap(callbacks_, *ctx_.hovered_map) ||
       (ctx_.overworld && ctx_.overworld->overworld_map(*ctx_.hovered_map)))) {
    return *ctx_.hovered_map;
  }
  return MapFromCanvasPosition(ctx_, callbacks_,
                               ctx_.ow_map_canvas->hover_mouse_pos());
}

bool CanvasNavigationManager::SelectMapUnderCursor() {
  if (!ctx_.ow_map_canvas || !ctx_.current_map) {
    return false;
  }
  const std::optional<int> map = MapUnderCursor();
  if (!map) {
    return false;
  }
  if (*ctx_.current_map != *map) {
    SelectMapForEditing(ctx_, callbacks_, *map, /*respect_pin=*/false);
  }
  return true;
}

void CanvasNavigationManager::HandleMapInteraction() {
  if (!ctx_.ow_map_canvas || !ctx_.current_mode || !ctx_.current_map_lock ||
      !ctx_.current_map) {
    return;
  }
  if (!ctx_.ow_map_canvas->IsMouseHovering()) {
    return;
  }

  const ImGuiIO& io = ImGui::GetIO();
  const float threshold = io.MouseDragThreshold;

  // Press ownership. This runs only while the canvas item is hovered (not
  // blocked by a popup), so it records only presses that land on the canvas.
  // io.MouseClickedTime names the latest left press: a release ends a press
  // this canvas owns only when that time still matches, so a press that
  // dismissed a popup or began on another window never selects on release.
  const std::optional<int> map_under_cursor = MapUnderCursor();
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    left_press_time_ = io.MouseClickedTime[ImGuiMouseButton_Left];
    left_press_map_ = map_under_cursor;
  }

  MapClickInput input;
  input.mode = *ctx_.current_mode;
  input.left_released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
  input.left_dragged = io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] >=
                       threshold * threshold;
  input.left_press_owned =
      left_press_map_.has_value() && map_under_cursor == left_press_map_ &&
      left_press_time_ == io.MouseClickedTime[ImGuiMouseButton_Left];
  input.right_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
  input.shift = io.KeyShift;
  input.entity_hovered =
      callbacks_.is_entity_hovered && callbacks_.is_entity_hovered();

  // Paint modes: the right-click Tile16 sample (and right-drag brush capture)
  // stays in TilePaintingManager::CheckForSelectRectangle, which runs after
  // this; sampling here too made every right-click select the tile twice.
  if (IsMapSelectClick(input)) {
    (void)SelectMapUnderCursor();
  }
  if (input.left_released) {
    left_press_map_.reset();
  }

  if (*ctx_.current_mode == EditingMode::MOUSE && !input.entity_hovered &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
      callbacks_.open_map_properties) {
    callbacks_.open_map_properties();
  }

  // Middle-drag is exclusively navigation. Pinning lives in the toolbar,
  // Ctrl+L shortcut, and context menu so panning cannot silently freeze tracking.
}

// =============================================================================
// Pan and Zoom
// =============================================================================

ImVec2 StickyWheelPan::Consume(ImVec2 wheel, float dt, float step_px,
                               float snap_px) {
  if (std::fabs(wheel.x) < kOverworldWheelDeadzone)
    wheel.x = 0.0f;
  if (std::fabs(wheel.y) < kOverworldWheelDeadzone)
    wheel.y = 0.0f;
  if (wheel.x == 0.0f && wheel.y == 0.0f) {
    idle_seconds += dt;
    if (idle_seconds >= kOverworldWheelIdleResetSec) {
      residual = ImVec2(0.0f, 0.0f);
    }
    return ImVec2(0.0f, 0.0f);
  }
  idle_seconds = 0.0f;

  const float snap = std::max(snap_px, 1.0f);
  auto axis = [&](float input, float& rest) -> float {
    if (input == 0.0f)
      return 0.0f;
    // Wheel up/left (positive) scrolls toward the origin.
    const float delta = -input * step_px;
    if ((delta > 0.0f) != (rest > 0.0f) && rest != 0.0f) {
      rest = 0.0f;  // Reversal: respond immediately, no leftover travel.
    }
    rest += delta;
    const float out = std::trunc(rest / snap) * snap;
    rest -= out;
    return out;
  };
  return ImVec2(axis(wheel.x, residual.x), axis(wheel.y, residual.y));
}

ImVec2 ScrollForZoomAtAnchor(ImVec2 scroll, ImVec2 anchor, float old_scale,
                             float new_scale) {
  if (old_scale <= 0.0f || new_scale <= 0.0f) {
    return scroll;
  }
  const float ratio = new_scale / old_scale;
  return ImVec2((scroll.x + anchor.x) * ratio - anchor.x,
                (scroll.y + anchor.y) * ratio - anchor.y);
}

ImVec2 CanvasNavigationManager::ContentSize() const {
  const float scale =
      ctx_.ow_map_canvas ? ctx_.ow_map_canvas->global_scale() : 1.0f;
  const ImVec2 canvas_size =
      ctx_.content_size.value_or(LayoutFor(callbacks_).CanvasSize());
  return ImVec2(canvas_size.x * scale, canvas_size.y * scale);
}

ImVec2 CanvasNavigationManager::ClampScroll(ImVec2 scroll) const {
  const ImVec2 content = ContentSize();
  const float max_x = std::max(0.0f, content.x - viewport_size_.x);
  const float max_y = std::max(0.0f, content.y - viewport_size_.y);
  // Whole pixels: fractional scroll makes pixel art shimmer while moving.
  return ImVec2(std::round(std::clamp(scroll.x, 0.0f, max_x)),
                std::round(std::clamp(scroll.y, 0.0f, max_y)));
}

void CanvasNavigationManager::SetScaleAboutAnchor(float new_scale,
                                                  ImVec2 anchor) {
  if (!ctx_.ow_map_canvas)
    return;
  pending_zoom_to_fit_ = false;
  const float old_scale = ctx_.ow_map_canvas->global_scale();
  const int world = ctx_.current_world ? *ctx_.current_world : 0;
  const float min_zoom =
      LayoutFor(callbacks_)
          .MinZoom(viewport_size_, world, DisplayedMapCount(ctx_, callbacks_),
                   kOverworldMinZoom);
  new_scale = SnapOverworldZoomStop(new_scale, kOverworldZoomSnapTolerance,
                                    min_zoom, kOverworldMaxZoom);
  if (new_scale == old_scale)
    return;
  const ImVec2 base = pending_scroll_.value_or(last_scroll_);
  ctx_.ow_map_canvas->set_global_scale(new_scale);
  if (old_scale > 0.0f) {
    pending_scroll_ = ScrollForZoomAtAnchor(base, anchor, old_scale, new_scale);
  }
}

void CanvasNavigationManager::ApplyZoomSteps(int steps, float /*factor*/,
                                             ImVec2 anchor) {
  if (!ctx_.ow_map_canvas || steps == 0)
    return;
  const int world = ctx_.current_world ? *ctx_.current_world : 0;
  const float min_zoom =
      LayoutFor(callbacks_)
          .MinZoom(viewport_size_, world, DisplayedMapCount(ctx_, callbacks_),
                   kOverworldMinZoom);
  SetScaleAboutAnchor(NextOverworldZoomStop(ctx_.ow_map_canvas->global_scale(),
                                            steps, min_zoom, kOverworldMaxZoom),
                      anchor);
}

void CanvasNavigationManager::ZoomBySteps(int steps, ImVec2 anchor) {
  ApplyZoomSteps(steps, kOverworldWheelZoomFactor, anchor);
}

void CanvasNavigationManager::BeginCanvasViewport() {
  if (!ctx_.ow_map_canvas) {
    return;
  }
  ImGuiIO& io = ImGui::GetIO();
  const bool any_popup =
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  const bool other_item_active =
      ImGui::IsAnyItemActive() && !canvas_item_hovered_;
  auto& link = GetPencilLink();
  if (link.nav == this && link.active() && link.pending) {
    pending_center_map_.reset();
    pending_center_world_tile_.reset();
    pending_scroll_world_.reset();
    pending_scroll_ = link.pending;
    link.pending.reset();
  }
  std::optional<ImVec2> target = pending_scroll_;
  pending_scroll_.reset();

  // ---- Drag pan -------------------------------------------------------------
  // Only a press that lands on the canvas starts a pan; drags that begin on
  // scrollbars, other panels, text inputs or popups never move the map.
  const bool over_entity =
      callbacks_.is_entity_hovered && callbacks_.is_entity_hovered();
  const bool dragging_entity =
      ctx_.is_dragging_entity && *ctx_.is_dragging_entity;
  if (pan_button_ < 0 && canvas_item_hovered_ && !io.WantTextInput &&
      !any_popup) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
      pan_button_ = ImGuiMouseButton_Middle;
      pan_active_ = true;  // Middle only pans: follow the cursor at once.
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
               ctx_.current_mode && *ctx_.current_mode == EditingMode::MOUSE &&
               !over_entity && !dragging_entity) {
      pan_button_ = ImGuiMouseButton_Left;
      pan_active_ = false;  // Becomes a pan once past the drag threshold.
    }
    if (pan_button_ >= 0) {
      pan_anchor_mouse_ = io.MousePos;
      pan_anchor_scroll_ = last_scroll_;
    }
  }
  if (pan_button_ >= 0) {
    if (pan_active_ && !io.WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      target = pan_anchor_scroll_;
      pan_button_ = -1;
      pan_active_ = false;
    } else if (!ImGui::IsMouseDown(pan_button_)) {
      pan_button_ = -1;
      pan_active_ = false;
    } else {
      if (!pan_active_ && ImGui::IsMouseDragging(pan_button_)) {
        pan_active_ = !dragging_entity;
      }
      if (pan_active_) {
        // Content stays pinned under the grab point: no drift, no inertia.
        target = ImVec2(
            pan_anchor_scroll_.x - (io.MousePos.x - pan_anchor_mouse_.x),
            pan_anchor_scroll_.y - (io.MousePos.y - pan_anchor_mouse_.y));
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
      }
    }
  }

  // ---- Wheel: pan in detents, Cmd/Ctrl+wheel zooms at the cursor -------------
  // Accept both Ctrl and Super (Cmd) so macOS browsers in WASM zoom reliably.
  const bool zoom_modifier = io.KeyCtrl || io.KeySuper;
  ImVec2 wheel(io.MouseWheelH, io.MouseWheel);
  if (!gui::IsMacPlatform() && io.KeyShift && wheel.x == 0.0f) {
    wheel = ImVec2(wheel.y, 0.0f);  // Shift+wheel scrolls horizontally.
  }
  OverworldWheelNavInput wheel_input;
  wheel_input.canvas_window_hovered = canvas_window_hovered_;
  wheel_input.pan_active = pan_active_;
  wheel_input.want_text_input = io.WantTextInput;
  wheel_input.any_popup_open = any_popup;
  wheel_input.other_item_active = other_item_active;
  wheel_input.zoom_modifier = zoom_modifier;
  wheel_input.wheel_x = wheel.x;
  wheel_input.wheel_y = wheel.y;

  const OverworldWheelAction wheel_action =
      ResolveOverworldWheelAction(wheel_input);
  bool had_zoom_wheel = false;
  if (wheel_action == OverworldWheelAction::kZoom) {
    had_zoom_wheel = true;
    zoom_idle_seconds_ = 0.0f;
    if ((wheel.y > 0.0f) != (zoom_residual_ > 0.0f) && zoom_residual_ != 0.0f) {
      zoom_residual_ = 0.0f;
    }
    zoom_residual_ += wheel.y;
    const int steps = static_cast<int>(
        std::trunc(zoom_residual_ / kOverworldWheelZoomUnitsPerStep));
    if (steps != 0) {
      zoom_residual_ -= steps * kOverworldWheelZoomUnitsPerStep;
      if (target) {
        pending_scroll_ = target;
      }
      const ImVec2 anchor(io.MousePos.x - viewport_min_.x,
                          io.MousePos.y - viewport_min_.y);
      ZoomBySteps(steps, anchor);
      target = pending_scroll_;
      pending_scroll_.reset();
    }
    // Consume wheel so downstream canvas/child handlers never double-zoom.
    io.MouseWheel = 0.0f;
  } else if (wheel_action == OverworldWheelAction::kPan) {
    const float scale = ctx_.ow_map_canvas->global_scale();
    // Whole-pixel detents. Multiplicative zoom is rarely a multiple of
    // 0.25, and rounding 8*scale away on the next frame walks the view
    // off the tile phase.
    const float snap = OverworldPanSnapScreenPx(scale);
    const float step = OverworldWheelPanStepPx(scale);
    const ImVec2 delta = wheel_pan_.Consume(wheel, io.DeltaTime, step, snap);
    if (delta.x != 0.0f || delta.y != 0.0f) {
      const ImVec2 base = target.value_or(last_scroll_);
      target = ImVec2(base.x + delta.x, base.y + delta.y);
    }
    io.MouseWheel = 0.0f;
    io.MouseWheelH = 0.0f;
  }
  if (!had_zoom_wheel) {
    zoom_idle_seconds_ += io.DeltaTime;
    if (zoom_idle_seconds_ >= kOverworldWheelZoomIdleResetSec) {
      zoom_residual_ = 0.0f;
    }
  }

  // Explicit content size keeps ImGui's clamp correct on the frame the scale
  // changes (the canvas item that would define it is submitted later).
  ImGui::SetNextWindowContentSize(ContentSize());
  if (target) {
    const ImVec2 clamped = viewport_known_ ? ClampScroll(*target)
                                           : ImVec2(std::max(0.0f, target->x),
                                                    std::max(0.0f, target->y));
    ImGui::SetNextWindowScroll(clamped);
    last_scroll_ = clamped;
  }
}

void CanvasNavigationManager::EndCanvasViewport(bool canvas_item_hovered) {
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  if (!window) {
    return;
  }
  const ImVec2 previous_size = viewport_size_;
  const bool had_viewport = viewport_known_;
  viewport_min_ = window->InnerRect.Min;
  viewport_size_ = window->InnerRect.GetSize();
  last_scroll_ = window->Scroll;
  auto& link = GetPencilLink();
  if (link.nav == this && link.active()) {
    link.scroll = last_scroll_;
    link.frame = ImGui::GetFrameCount();
  }
  canvas_item_hovered_ = canvas_item_hovered;
  canvas_window_hovered_ = ImGui::IsWindowHovered();
  viewport_known_ = viewport_size_.x > 0.0f && viewport_size_.y > 0.0f;
  const bool size_stable = had_viewport &&
                           previous_size.x == viewport_size_.x &&
                           previous_size.y == viewport_size_.y;
  if (viewport_known_ && pending_center_map_) {
    const int map = *pending_center_map_;
    // Scrollbars can change InnerRect after the first content frame. Recenter
    // until the measured size settles, then release this startup request.
    if (size_stable) {
      pending_center_map_.reset();
    }
    CenterOnMap(map);
  }
  if (viewport_known_ && pending_center_world_tile_) {
    const auto [world_x, world_y] = *pending_center_world_tile_;
    if (size_stable) {
      pending_center_world_tile_.reset();
    }
    CenterOnWorldTile(world_x, world_y);
  }
  if (viewport_known_ && pending_scroll_world_) {
    const int world = *pending_scroll_world_;
    if (size_stable) {
      pending_scroll_world_.reset();
    }
    ScrollToWorldBlock(world);
  }
  if (viewport_known_ && pending_zoom_to_fit_) {
    const bool keep_pending = !size_stable;
    ZoomToFit();
    pending_zoom_to_fit_ = keep_pending;
  }
}

void CanvasNavigationManager::SuspendHoverFollowUntilMouseMoves() {
  hover_follow_suspended_at_ =
      ImGui::GetCurrentContext() ? ImGui::GetIO().MousePos : ImVec2(0, 0);
}

void CanvasNavigationManager::ZoomIn() {
  ApplyZoomSteps(1, kOverworldButtonZoomFactor,
                 ImVec2(viewport_size_.x * 0.5f, viewport_size_.y * 0.5f));
}

void CanvasNavigationManager::ZoomOut() {
  ApplyZoomSteps(-1, kOverworldButtonZoomFactor,
                 ImVec2(viewport_size_.x * 0.5f, viewport_size_.y * 0.5f));
}

void CanvasNavigationManager::ZoomToFit() {
  if (!ctx_.ow_map_canvas) {
    return;
  }
  pending_center_map_.reset();
  pending_center_world_tile_.reset();
  pending_scroll_world_.reset();
  if (!viewport_known_) {
    pending_zoom_to_fit_ = true;
    return;
  }
  pending_zoom_to_fit_ = false;
  const int world = ctx_.current_world ? *ctx_.current_world : 0;
  const float scale =
      LayoutFor(callbacks_)
          .FitScale(viewport_size_, world, DisplayedMapCount(ctx_, callbacks_),
                    kOverworldMaxZoom);
  ctx_.ow_map_canvas->set_global_scale(scale);
  pending_scroll_ = ImVec2(0.0f, 0.0f);
}

void CanvasNavigationManager::SetZoomScale(float new_scale) {
  if (!ctx_.ow_map_canvas || !std::isfinite(new_scale) || new_scale <= 0.0f) {
    return;
  }
  pending_zoom_to_fit_ = false;
  if (std::fabs(new_scale - kOverworldDefaultZoom) <= 1e-4f) {
    ResetZoomToTrueSize();
    return;
  }
  if (viewport_known_) {
    SetScaleAboutAnchor(
        new_scale, ImVec2(viewport_size_.x * 0.5f, viewport_size_.y * 0.5f));
    return;
  }
  const int world = ctx_.current_world ? *ctx_.current_world : 0;
  const float min_zoom =
      LayoutFor(callbacks_)
          .MinZoom(viewport_size_, world, DisplayedMapCount(ctx_, callbacks_),
                   kOverworldMinZoom);
  ctx_.ow_map_canvas->set_global_scale(SnapOverworldZoomStop(
      new_scale, kOverworldZoomSnapTolerance, min_zoom, kOverworldMaxZoom));
}

void CanvasNavigationManager::ResetZoomToTrueSize() {
  if (!ctx_.ow_map_canvas) {
    return;
  }
  pending_zoom_to_fit_ = false;
  pending_center_world_tile_.reset();
  pending_scroll_world_.reset();
  if (!viewport_known_) {
    ctx_.ow_map_canvas->set_global_scale(kOverworldDefaultZoom);
    return;
  }
  const float old_scale = ctx_.ow_map_canvas->global_scale();
  const ImVec2 canvas_size =
      ctx_.content_size.value_or(LayoutFor(callbacks_).CanvasSize());
  const ImVec2 old_content(canvas_size.x * old_scale,
                           canvas_size.y * old_scale);
  const bool zoomed_out_overview = old_scale < kOverworldDefaultZoom &&
                                   (old_content.x <= viewport_size_.x + 1.0f ||
                                    old_content.y <= viewport_size_.y + 1.0f);
  if (zoomed_out_overview && ctx_.current_map && *ctx_.current_map >= 0 &&
      *ctx_.current_map < DisplayedMapCount(ctx_, callbacks_)) {
    ctx_.ow_map_canvas->set_global_scale(kOverworldDefaultZoom);
    CenterOnMap(*ctx_.current_map);
    return;
  }
  SetScaleAboutAnchor(kOverworldDefaultZoom,
                      ImVec2(viewport_size_.x * 0.5f, viewport_size_.y * 0.5f));
}

void CanvasNavigationManager::ResetOverworldView() {
  pending_center_map_.reset();
  pending_center_world_tile_.reset();
  pending_scroll_world_.reset();
  pending_zoom_to_fit_ = false;
  if (ctx_.ow_map_canvas) {
    ctx_.ow_map_canvas->set_global_scale(kOverworldDefaultZoom);
  }
  pending_scroll_ = ImVec2(0.0f, 0.0f);
}

void CanvasNavigationManager::CenterOverworldView() {
  if (ctx_.current_map) {
    CenterOnMap(*ctx_.current_map);
  }
}

void CanvasNavigationManager::CenterOnMap(int map_id) {
  const int map_count = DisplayedMapCount(ctx_, callbacks_);
  if (!ctx_.ow_map_canvas || map_id < 0 || map_id >= map_count) {
    return;
  }
  pending_center_world_tile_.reset();
  pending_scroll_world_.reset();
  pending_zoom_to_fit_ = false;
  // Startup jumps arrive before the canvas child has a measured viewport.
  // Wait for that size rather than placing the map's center at the top-left.
  if (!viewport_known_) {
    pending_center_map_ = map_id;
    return;
  }
  float scale = ctx_.ow_map_canvas->global_scale();
  if (scale <= 0.0f)
    scale = 1.0f;
  const ImVec2 map_origin = LayoutFor(callbacks_).MapOrigin(map_id);
  const float center_x = (map_origin.x + kOverworldMapSize / 2.0f) * scale;
  const float center_y = (map_origin.y + kOverworldMapSize / 2.0f) * scale;
  pending_scroll_ = ImVec2(center_x - viewport_size_.x * 0.5f,
                           center_y - viewport_size_.y * 0.5f);
}

void CanvasNavigationManager::CenterOnWorldTile(int world_x, int world_y) {
  if (!ctx_.ow_map_canvas) {
    return;
  }
  pending_center_map_.reset();
  pending_scroll_world_.reset();
  pending_zoom_to_fit_ = false;
  if (!viewport_known_ || pending_center_world_tile_) {
    pending_center_world_tile_ = {world_x, world_y};
  }
  if (!viewport_known_) {
    return;
  }
  const int world = ctx_.current_world ? *ctx_.current_world : 0;
  const ImVec2 block = LayoutFor(callbacks_).BlockOrigin(world);
  const float scale = std::max(ctx_.ow_map_canvas->global_scale(), 0.01f);
  pending_scroll_ = ImVec2(
      (block.x + world_x * 16.0f + 8.0f) * scale - viewport_size_.x * 0.5f,
      (block.y + world_y * 16.0f + 8.0f) * scale - viewport_size_.y * 0.5f);
}

void CanvasNavigationManager::ScrollToWorldBlock(int world) {
  if (!ctx_.ow_map_canvas) {
    return;
  }
  pending_center_map_.reset();
  pending_center_world_tile_.reset();
  pending_zoom_to_fit_ = false;
  if (!viewport_known_) {
    pending_scroll_world_ = world;
    return;
  }
  const OverworldCanvasLayout layout = LayoutFor(callbacks_);
  const int clamped_world = std::clamp(world, 0, kOverworldWorldCount - 1);
  if (layout.IsUnified() && !layout.IsWorldVisible(clamped_world)) {
    return;
  }
  if (layout.IsSingleWorld()) {
    CenterOnMap(OverworldCanvasLayout::WorldStartMap(clamped_world));
    return;
  }
  float scale = ctx_.ow_map_canvas->global_scale();
  const float block_fit = std::min(viewport_size_.x / kOverworldWorldBlockPx,
                                   viewport_size_.y / kOverworldWorldBlockPx);
  if (scale < block_fit * 0.9f) {
    // Unified overview zoom is allowed down to the layout floor, so scrolling
    // to a block does not snap a 2% view back to the single-world 10% minimum.
    const float min_zoom = kUnifiedOverworldMinZoomFloor;
    scale = std::clamp(block_fit, min_zoom, kOverworldMaxZoom);
    ctx_.ow_map_canvas->set_global_scale(scale);
  }
  const ImVec2 block = layout.BlockOrigin(clamped_world);
  const float center_x = (block.x + kOverworldWorldBlockPx * 0.5f) * scale;
  const float center_y = (block.y + kOverworldWorldBlockPx * 0.5f) * scale;
  pending_scroll_ = ImVec2(center_x - viewport_size_.x * 0.5f,
                           center_y - viewport_size_.y * 0.5f);
}

// =============================================================================
// Blockset Selector Synchronization
// =============================================================================

void CanvasNavigationManager::ScrollBlocksetCanvasToCurrentTile() {
  if (ctx_.blockset_selector && *ctx_.blockset_selector &&
      ctx_.current_tile16) {
    (*ctx_.blockset_selector)->ScrollToTile(*ctx_.current_tile16);
    return;
  }

  // CRITICAL FIX: Do NOT use fallback scrolling from overworld canvas context!
  // The fallback code uses ImGui::SetScrollX/Y which scrolls the CURRENT
  // window, and when called from CheckForSelectRectangle() during overworld
  // canvas rendering, it incorrectly scrolls the overworld canvas instead of
  // the tile16 selector.
  //
  // The blockset_selector_ should always be available in modern code paths.
  // If it's not available, we skip scrolling rather than scroll the wrong
  // window.
}

void CanvasNavigationManager::UpdateBlocksetSelectorState() {
  if (!ctx_.blockset_selector || !*ctx_.blockset_selector ||
      !ctx_.current_tile16) {
    return;
  }

  (*ctx_.blockset_selector)
      ->SetTileCount(callbacks_.editable_tile16_count
                         ? callbacks_.editable_tile16_count()
                         : zelda3::kNumTile16Individual);
  (*ctx_.blockset_selector)->SetSelectedTile(*ctx_.current_tile16);
}

// =============================================================================
// Background Pre-loading
// =============================================================================

void CanvasNavigationManager::QueueAdjacentMapsForPreload(int center_map) {
#ifdef __EMSCRIPTEN__
  // WASM: Skip pre-loading entirely - it blocks the main thread and causes
  // stuttering. The tileset cache and debouncing provide enough optimization.
  return;
#endif

  if (!ctx_.overworld || center_map < 0 ||
      center_map >= ctx_.overworld->inspected_map_count() ||
      IsProjectTerrainMap(callbacks_, center_map)) {
    return;
  }

  preload_queue_.clear();

  // Calculate grid position (8x8 maps per world)
  const int world = OverworldCanvasLayout::WorldForMap(center_map);
  const int world_offset = OverworldCanvasLayout::WorldStartMap(world);
  const int map_x = OverworldCanvasLayout::GridX(center_map);
  const int map_y = OverworldCanvasLayout::GridY(center_map);
  const int max_rows =
      center_map >= zelda3::kSpecialWorldMapIdStart &&
              DisplayedMapCount(ctx_, callbacks_) <= zelda3::kNumOverworldMaps
          ? 4
          : 8;

  // Add adjacent maps (4-connected neighbors)
  static const int dx[] = {-1, 1, 0, 0};
  static const int dy[] = {0, 0, -1, 1};

  for (int i = 0; i < 4; ++i) {
    int nx = map_x + dx[i];
    int ny = map_y + dy[i];

    // Check bounds (world grid; standard special world is 4 rows, expanded is 8)
    if (nx >= 0 && nx < 8 && ny >= 0 && ny < max_rows) {
      int neighbor_index = world_offset + ny * 8 + nx;
      // Only queue if not already built
      if (neighbor_index >= 0 &&
          neighbor_index < ctx_.overworld->inspected_map_count() &&
          !IsProjectTerrainMap(callbacks_, neighbor_index) &&
          ctx_.overworld->overworld_map(neighbor_index) &&
          !ctx_.overworld->overworld_map(neighbor_index)->is_built()) {
        preload_queue_.push_back(neighbor_index);
      }
    }
  }
}

void CanvasNavigationManager::ProcessPreloadQueue() {
#ifdef __EMSCRIPTEN__
  // WASM: Pre-loading disabled - each EnsureMapBuilt call blocks for 100-200ms
  // which causes unacceptable frame drops. Native builds use this for smoother
  // UX.
  return;
#endif

  if (!ctx_.overworld || preload_queue_.empty()) {
    return;
  }

  // Process one map per frame to avoid blocking (native only)
  int map_to_preload = preload_queue_.back();
  preload_queue_.pop_back();
  if (IsProjectTerrainMap(callbacks_, map_to_preload) ||
      !ctx_.overworld->overworld_map(map_to_preload)) {
    return;
  }

  // Silent build - don't update UI state
  auto status = ctx_.overworld->EnsureMapBuilt(map_to_preload);
  if (!status.ok()) {
    // Log but don't interrupt - this is background work
    LOG_DEBUG("CanvasNavigationManager",
              "Background preload of map %d failed: %s", map_to_preload,
              status.message().data());
  }
}

}  // namespace yaze::editor
