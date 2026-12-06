#include "canvas_interaction_handler.h"

#include <algorithm>
#include <cmath>

#include "app/gui/canvas/canvas_interaction.h"
#include "app/gui/core/draw_sampling.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

namespace {

// Helper function to align position to grid (local version)
ImVec2 AlignToGridLocal(ImVec2 pos, float grid_step) {
  return ImVec2(std::floor(pos.x / grid_step) * grid_step,
                std::floor(pos.y / grid_step) * grid_step);
}

}  // namespace

void CanvasInteractionHandler::Initialize(const std::string& canvas_id) {
  canvas_id_ = canvas_id;
  ClearState();
}

void CanvasInteractionHandler::ClearState() {
  hover_points_.clear();
  selected_points_.clear();
  selected_tiles_.clear();
  rectangle_drag_ = {};
  drawn_tile_pos_ = ImVec2(-1, -1);
  mouse_pos_in_canvas_ = ImVec2(0, 0);
  selected_tile_pos_ = ImVec2(-1, -1);
  rect_select_active_ = false;
  is_dragging_tile_ = false;
  start_drag_pos_ = ImVec2(0, 0);
  pointer_state_ = CanvasPointerState::kIdle;
  pointer_captured_ = false;
  suppress_until_primary_release_ = false;
  pointer_anchor_screen_ = ImVec2(0, 0);
  pointer_anchor_canvas_ = ImVec2(0, 0);
  pointer_current_canvas_ = ImVec2(0, 0);
}

void CanvasInteractionHandler::SetDragHysteresis(float pixels) {
  drag_hysteresis_px_ = std::isfinite(pixels) ? std::max(0.0f, pixels) : 0.0f;
}

void CanvasInteractionHandler::CancelActiveInteraction() {
  pointer_state_ = CanvasPointerState::kIdle;
  pointer_captured_ = false;
  is_dragging_tile_ = false;
  rect_select_active_ = false;
  rectangle_drag_ = {};
  selected_points_.clear();
  selected_tiles_.clear();
  hover_points_.clear();
}

CanvasPointerEvent CanvasInteractionHandler::StepPointer(
    const CanvasPointerInput& input) {
  if (suppress_until_primary_release_) {
    if (!input.primary_down) {
      suppress_until_primary_release_ = false;
    }
    return CanvasPointerEvent::kNone;
  }

  if (pointer_state_ == CanvasPointerState::kIdle) {
    if (!input.is_hovered || !input.primary_pressed || input.want_text_input) {
      return CanvasPointerEvent::kNone;
    }
    pointer_anchor_screen_ = input.pointer_screen_pos;
    pointer_anchor_canvas_ = input.pointer_canvas_pos;
    pointer_current_canvas_ = input.pointer_canvas_pos;
    mouse_pos_in_canvas_ = input.pointer_canvas_pos;
    pointer_captured_ = true;

    const bool is_paint_mode =
        current_mode_ == TileInteractionMode::kPaintSingle ||
        current_mode_ == TileInteractionMode::kPaintDrag ||
        current_mode_ == TileInteractionMode::kColorPaint;
    if (is_paint_mode) {
      pointer_state_ = CanvasPointerState::kActivePaint;
      drawn_tile_pos_ = input.pointer_canvas_pos;
      if (input.cancel_requested) {
        const bool hold_suppress = input.primary_down;
        CancelActiveInteraction();
        suppress_until_primary_release_ = hold_suppress;
        return CanvasPointerEvent::kCancelled;
      }
      if (!input.primary_down || input.primary_released) {
        pointer_state_ = CanvasPointerState::kIdle;
        pointer_captured_ = false;
        return CanvasPointerEvent::kCommitted;
      }
      return CanvasPointerEvent::kStarted;
    }

    pointer_state_ = CanvasPointerState::kPendingDrag;
    if (input.cancel_requested) {
      const bool hold_suppress = input.primary_down;
      CancelActiveInteraction();
      suppress_until_primary_release_ = hold_suppress;
      return CanvasPointerEvent::kCancelled;
    }
    if (!input.primary_down || input.primary_released) {
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
      return CanvasPointerEvent::kNone;
    }
    return CanvasPointerEvent::kNone;
  }

  // Active or pending gesture: check cancellation first (Esc / right-click).
  if (input.cancel_requested) {
    const bool hold_suppress = input.primary_down;
    CancelActiveInteraction();
    suppress_until_primary_release_ = hold_suppress;
    return CanvasPointerEvent::kCancelled;
  }

  // Retain pointer capture even when moving outside the canvas bounds.
  pointer_current_canvas_ = input.pointer_canvas_pos;
  mouse_pos_in_canvas_ = input.pointer_canvas_pos;

  if (!input.primary_down || input.primary_released) {
    const CanvasPointerState prev = pointer_state_;
    pointer_state_ = CanvasPointerState::kIdle;
    pointer_captured_ = false;
    is_dragging_tile_ = false;

    if (prev == CanvasPointerState::kPendingDrag) {
      rect_select_active_ = false;
      selected_points_.clear();
      return CanvasPointerEvent::kNone;
    }
    if (prev == CanvasPointerState::kActiveMarquee) {
      selected_points_.clear();
      selected_points_.push_back(pointer_anchor_canvas_);
      selected_points_.push_back(pointer_current_canvas_);
      rect_select_active_ = true;
    } else if (prev == CanvasPointerState::kActivePaint) {
      drawn_tile_pos_ = pointer_current_canvas_;
    }
    return CanvasPointerEvent::kCommitted;
  }

  pointer_captured_ = true;
  if (pointer_state_ == CanvasPointerState::kPendingDrag) {
    const float dx = input.pointer_screen_pos.x - pointer_anchor_screen_.x;
    const float dy = input.pointer_screen_pos.y - pointer_anchor_screen_.y;
    if (std::hypot(dx, dy) >= drag_hysteresis_px_) {
      if (current_mode_ == TileInteractionMode::kSelectRectangle) {
        pointer_state_ = CanvasPointerState::kActiveMarquee;
        rect_select_active_ = true;
        selected_points_.clear();
        selected_points_.push_back(pointer_anchor_canvas_);
        selected_points_.push_back(pointer_current_canvas_);
      } else {
        pointer_state_ = CanvasPointerState::kActiveDrag;
        is_dragging_tile_ = true;
        start_drag_pos_ = pointer_anchor_canvas_;
      }
      return CanvasPointerEvent::kStarted;
    }
    return CanvasPointerEvent::kNone;
  }

  if (pointer_state_ == CanvasPointerState::kActiveMarquee) {
    selected_points_.clear();
    selected_points_.push_back(pointer_anchor_canvas_);
    selected_points_.push_back(pointer_current_canvas_);
    rect_select_active_ = true;
  } else if (pointer_state_ == CanvasPointerState::kActivePaint) {
    drawn_tile_pos_ = pointer_current_canvas_;
  }
  return CanvasPointerEvent::kUpdated;
}

TileInteractionResult CanvasInteractionHandler::Update(
    ImVec2 canvas_p0, ImVec2 scrolling, float /*global_scale*/,
    float /*tile_size*/, ImVec2 /*canvas_size*/, bool is_hovered) {
  TileInteractionResult result;

  if (!is_hovered) {
    hover_points_.clear();
    return result;
  }

  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  mouse_pos_in_canvas_ =
      ImVec2(imgui_io.MousePos.x - origin.x, imgui_io.MousePos.y - origin.y);

  // Update based on current mode - each mode is handled by its specific Draw
  // method This method exists for future state updates if needed
  (void)current_mode_;  // Suppress unused warning

  return result;
}

bool CanvasInteractionHandler::DrawTilePainter(
    const gfx::Bitmap& bitmap, ImDrawList* draw_list, ImVec2 canvas_p0,
    ImVec2 scrolling, float global_scale, float tile_size, bool is_hovered) {
  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(imgui_io.MousePos.x - origin.x,
                         imgui_io.MousePos.y - origin.y);
  const auto scaled_size = tile_size * global_scale;

  if (suppress_until_primary_release_) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      suppress_until_primary_release_ = false;
    }
    if (!is_hovered) {
      hover_points_.clear();
    }
    return false;
  }

  const bool paint_captured =
      pointer_captured_ && pointer_state_ == CanvasPointerState::kActivePaint;
  if (paint_captured &&
      ((!imgui_io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
    const bool hold_suppress = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    CancelActiveInteraction();
    suppress_until_primary_release_ = hold_suppress;
    return false;
  }

  // Clear hover when not hovering (but retain pointer capture across edges).
  if (!is_hovered) {
    hover_points_.clear();
    if (paint_captured && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
    }
    return false;
  }

  // Reset previous hover
  hover_points_.clear();

  // Calculate grid-aligned paint position
  ImVec2 paint_pos = AlignToGridLocal(mouse_pos, scaled_size);
  mouse_pos_in_canvas_ = paint_pos;
  auto paint_pos_end =
      ImVec2(paint_pos.x + scaled_size, paint_pos.y + scaled_size);

  hover_points_.push_back(paint_pos);
  hover_points_.push_back(paint_pos_end);

  // Draw preview of tile at hover position
  if (bitmap.is_active() && draw_list) {
    ScopedNearestSampling nearest_sampling(draw_list);
    draw_list->AddImage(reinterpret_cast<ImTextureID>(bitmap.texture()),
                        ImVec2(origin.x + paint_pos.x, origin.y + paint_pos.y),
                        ImVec2(origin.x + paint_pos.x + scaled_size,
                               origin.y + paint_pos.y + scaled_size),
                        ImVec2(0, 0), ImVec2(1, 1),
                        ImGui::GetColorU32(ImVec4(1, 1, 1, 1)));
  }

  // Check for paint action with pointer capture
  if (!imgui_io.WantTextInput && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    pointer_state_ = CanvasPointerState::kActivePaint;
    pointer_captured_ = true;
    pointer_anchor_screen_ = imgui_io.MousePos;
    pointer_anchor_canvas_ = paint_pos;
    pointer_current_canvas_ = paint_pos;
    drawn_tile_pos_ = paint_pos;
    return true;
  }
  if (pointer_captured_ && pointer_state_ == CanvasPointerState::kActivePaint) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      pointer_current_canvas_ = paint_pos;
      if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        drawn_tile_pos_ = paint_pos;
        return true;
      }
    } else {
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
    }
  }

  return false;
}

bool CanvasInteractionHandler::DrawTilemapPainter(
    gfx::Tilemap& tilemap, int current_tile, ImDrawList* draw_list,
    ImVec2 canvas_p0, ImVec2 scrolling, float global_scale, bool is_hovered) {
  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(imgui_io.MousePos.x - origin.x,
                         imgui_io.MousePos.y - origin.y);

  // Safety check
  if (!tilemap.atlas.is_active() || tilemap.tile_size.x <= 0) {
    return false;
  }

  const auto scaled_size = tilemap.tile_size.x * global_scale;

  if (suppress_until_primary_release_) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      suppress_until_primary_release_ = false;
    }
    if (!is_hovered) {
      hover_points_.clear();
    }
    return false;
  }

  const bool paint_captured =
      pointer_captured_ && pointer_state_ == CanvasPointerState::kActivePaint;
  if (paint_captured &&
      ((!imgui_io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
    const bool hold_suppress = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    CancelActiveInteraction();
    suppress_until_primary_release_ = hold_suppress;
    return false;
  }

  if (!is_hovered) {
    hover_points_.clear();
    if (paint_captured && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
    }
    return false;
  }

  hover_points_.clear();

  ImVec2 paint_pos = AlignToGrid(mouse_pos, scaled_size);
  mouse_pos_in_canvas_ = paint_pos;

  hover_points_.push_back(paint_pos);
  hover_points_.push_back(
      ImVec2(paint_pos.x + scaled_size, paint_pos.y + scaled_size));

  // Draw tile preview from atlas
  if (tilemap.atlas.is_active() && tilemap.atlas.texture() && draw_list) {
    int tiles_per_row = tilemap.atlas.width() / tilemap.tile_size.x;
    if (tiles_per_row > 0) {
      int tile_x = (current_tile % tiles_per_row) * tilemap.tile_size.x;
      int tile_y = (current_tile / tiles_per_row) * tilemap.tile_size.y;

      if (tile_x >= 0 && tile_x < tilemap.atlas.width() && tile_y >= 0 &&
          tile_y < tilemap.atlas.height()) {
        ImVec2 uv0 =
            ImVec2(static_cast<float>(tile_x) / tilemap.atlas.width(),
                   static_cast<float>(tile_y) / tilemap.atlas.height());
        ImVec2 uv1 = ImVec2(static_cast<float>(tile_x + tilemap.tile_size.x) /
                                tilemap.atlas.width(),
                            static_cast<float>(tile_y + tilemap.tile_size.y) /
                                tilemap.atlas.height());

        ScopedNearestSampling nearest_sampling(draw_list);
        draw_list->AddImage(
            reinterpret_cast<ImTextureID>(tilemap.atlas.texture()),
            ImVec2(origin.x + paint_pos.x, origin.y + paint_pos.y),
            ImVec2(origin.x + paint_pos.x + scaled_size,
                   origin.y + paint_pos.y + scaled_size),
            uv0, uv1, ImGui::GetColorU32(ImVec4(1, 1, 1, 1)));
      }
    }
  }

  if (!imgui_io.WantTextInput && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    pointer_state_ = CanvasPointerState::kActivePaint;
    pointer_captured_ = true;
    pointer_anchor_screen_ = imgui_io.MousePos;
    pointer_anchor_canvas_ = paint_pos;
    pointer_current_canvas_ = paint_pos;
    drawn_tile_pos_ = paint_pos;
    return true;
  }
  if (pointer_captured_ && pointer_state_ == CanvasPointerState::kActivePaint) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      pointer_current_canvas_ = paint_pos;
      if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        drawn_tile_pos_ = paint_pos;
        return true;
      }
    } else {
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
    }
  }

  return false;
}

bool CanvasInteractionHandler::DrawSolidTilePainter(
    const ImVec4& color, ImDrawList* draw_list, ImVec2 canvas_p0,
    ImVec2 scrolling, float global_scale, float tile_size, bool is_hovered) {
  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(imgui_io.MousePos.x - origin.x,
                         imgui_io.MousePos.y - origin.y);
  auto scaled_tile_size = tile_size * global_scale;

  if (suppress_until_primary_release_) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      suppress_until_primary_release_ = false;
    }
    if (!is_hovered) {
      hover_points_.clear();
    }
    return false;
  }

  const bool paint_captured =
      pointer_captured_ && pointer_state_ == CanvasPointerState::kActivePaint;
  if (paint_captured &&
      ((!imgui_io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
    const bool hold_suppress = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    CancelActiveInteraction();
    suppress_until_primary_release_ = hold_suppress;
    return false;
  }

  if (!is_hovered) {
    hover_points_.clear();
    if (paint_captured && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
      is_dragging_tile_ = false;
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
      drawn_tile_pos_ = start_drag_pos_;
      return true;
    }
    if (paint_captured && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      is_dragging_tile_ = false;
      pointer_state_ = CanvasPointerState::kIdle;
      pointer_captured_ = false;
    }
    return false;
  }

  hover_points_.clear();

  ImVec2 paint_pos = AlignToGrid(mouse_pos, scaled_tile_size);
  mouse_pos_in_canvas_ = paint_pos;

  // Clamp to canvas bounds (assuming canvas_size from Update)
  // For now, skip clamping as we don't have canvas_size here

  hover_points_.push_back(paint_pos);
  hover_points_.push_back(
      ImVec2(paint_pos.x + scaled_tile_size, paint_pos.y + scaled_tile_size));

  if (draw_list) {
    draw_list->AddRectFilled(
        ImVec2(origin.x + paint_pos.x + 1, origin.y + paint_pos.y + 1),
        ImVec2(origin.x + paint_pos.x + scaled_tile_size,
               origin.y + paint_pos.y + scaled_tile_size),
        IM_COL32(color.x * 255, color.y * 255, color.z * 255, 255));
  }

  if (!imgui_io.WantTextInput && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    is_dragging_tile_ = true;
    start_drag_pos_ = paint_pos;
    pointer_state_ = CanvasPointerState::kActivePaint;
    pointer_captured_ = true;
    pointer_anchor_screen_ = imgui_io.MousePos;
    pointer_anchor_canvas_ = paint_pos;
    pointer_current_canvas_ = paint_pos;
  }

  if (is_dragging_tile_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    is_dragging_tile_ = false;
    pointer_state_ = CanvasPointerState::kIdle;
    pointer_captured_ = false;
    drawn_tile_pos_ = start_drag_pos_;
    return true;
  }

  return false;
}

bool CanvasInteractionHandler::DrawTileSelector(ImDrawList* /*draw_list*/,
                                                ImVec2 canvas_p0,
                                                ImVec2 scrolling,
                                                float tile_size,
                                                bool is_hovered) {
  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(imgui_io.MousePos.x - origin.x,
                         imgui_io.MousePos.y - origin.y);

  if (is_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    hover_points_.clear();
    ImVec2 painter_pos = AlignToGridLocal(mouse_pos, tile_size);

    hover_points_.push_back(painter_pos);
    hover_points_.push_back(
        ImVec2(painter_pos.x + tile_size, painter_pos.y + tile_size));
    mouse_pos_in_canvas_ = painter_pos;
  }

  if (is_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    return true;
  }

  return false;
}

bool CanvasInteractionHandler::DrawSelectRect(
    int current_map, ImDrawList* draw_list, ImVec2 canvas_p0, ImVec2 scrolling,
    float global_scale, float tile_size, bool is_hovered) {
  const ImGuiIO& imgui_io = ImGui::GetIO();

  if (suppress_until_primary_release_) {
    rectangle_drag_.Update(false, ImGuiMouseButton_Right, {});
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
      suppress_until_primary_release_ = false;
    }
    return false;
  }

  const bool marquee_captured =
      pointer_captured_ &&
      (pointer_state_ == CanvasPointerState::kPendingDrag ||
       pointer_state_ == CanvasPointerState::kActiveMarquee);
  if (marquee_captured &&
      ((!imgui_io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) ||
       ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
    const bool hold_suppress = ImGui::IsMouseDown(ImGuiMouseButton_Right);
    CancelActiveInteraction();
    suppress_until_primary_release_ = hold_suppress;
    return false;
  }

  if (!is_hovered) {
    rectangle_drag_.Update(false, ImGuiMouseButton_Right, {});
    if (marquee_captured && ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
      // Retain pointer capture while crossing canvas edges until release.
      pointer_captured_ = true;
    } else {
      if (marquee_captured) {
        pointer_state_ = CanvasPointerState::kIdle;
        pointer_captured_ = false;
      }
      if (selected_points_.empty()) {
        rect_select_active_ = false;
      }
    }
    return false;
  }

  CanvasGeometry geometry;
  geometry.canvas_p0 = canvas_p0;
  geometry.scrolling = scrolling;
  geometry.scaled_size =
      ImVec2(tile_size * global_scale, tile_size * global_scale);
  geometry.canvas_sz = ImVec2(tile_size, tile_size);

  if (!imgui_io.WantTextInput &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    pointer_state_ = CanvasPointerState::kPendingDrag;
    pointer_captured_ = true;
    pointer_anchor_screen_ = imgui_io.MousePos;
  }

  // Call new event-based function
  RectSelectionEvent event = HandleRectangleSelection(
      rectangle_drag_, geometry, current_map, tile_size, draw_list, is_hovered);

  // Update internal state for backward compatibility
  if (event.is_complete) {
    const float drag_distance =
        std::hypot(imgui_io.MousePos.x - pointer_anchor_screen_.x,
                   imgui_io.MousePos.y - pointer_anchor_screen_.y);
    const bool exceeded_hysteresis =
        pointer_state_ == CanvasPointerState::kActiveMarquee ||
        drag_distance >= drag_hysteresis_px_;
    pointer_state_ = CanvasPointerState::kIdle;
    pointer_captured_ = false;
    if (!exceeded_hysteresis) {
      selected_points_.clear();
      rect_select_active_ = false;
      return false;
    }
    selected_tiles_ = event.selected_tiles;
    selected_points_.clear();
    selected_points_.push_back(event.start_pos);
    selected_points_.push_back(event.end_pos);
    rect_select_active_ = true;
    return true;
  }

  if (!event.selected_tiles.empty() && !event.is_complete) {
    // Single tile selection
    selected_tile_pos_ = event.selected_tiles[0];
    selected_points_.clear();
    rect_select_active_ = false;
    pointer_anchor_canvas_ = event.start_pos;
    pointer_current_canvas_ = event.start_pos;
  }

  if (event.is_active) {
    pointer_captured_ = true;
    pointer_current_canvas_ = event.end_pos;
    if (pointer_state_ == CanvasPointerState::kPendingDrag) {
      const float drag_distance =
          std::hypot(imgui_io.MousePos.x - pointer_anchor_screen_.x,
                     imgui_io.MousePos.y - pointer_anchor_screen_.y);
      if (drag_distance >= drag_hysteresis_px_) {
        pointer_state_ = CanvasPointerState::kActiveMarquee;
      }
    }
    rect_select_active_ =
        (pointer_state_ == CanvasPointerState::kActiveMarquee);
  } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
    pointer_state_ = CanvasPointerState::kIdle;
    pointer_captured_ = false;
    rect_select_active_ = false;
  }

  return false;
}

// Helper methods - these are thin wrappers that could be static but kept as
// instance methods for potential future state access
ImVec2 CanvasInteractionHandler::AlignPosToGrid(ImVec2 pos, float grid_step) {
  return AlignToGridLocal(pos, grid_step);
}

ImVec2 CanvasInteractionHandler::GetMousePosition(ImVec2 canvas_p0,
                                                  ImVec2 scrolling) {
  const ImGuiIO& imgui_io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  return ImVec2(imgui_io.MousePos.x - origin.x, imgui_io.MousePos.y - origin.y);
}

bool CanvasInteractionHandler::IsMouseClicked(ImGuiMouseButton button) {
  return ImGui::IsMouseClicked(button);
}

bool CanvasInteractionHandler::IsMouseDoubleClicked(ImGuiMouseButton button) {
  return ImGui::IsMouseDoubleClicked(button);
}

bool CanvasInteractionHandler::IsMouseDragging(ImGuiMouseButton button) {
  return ImGui::IsMouseDragging(button);
}

bool CanvasInteractionHandler::IsMouseReleased(ImGuiMouseButton button) {
  return ImGui::IsMouseReleased(button);
}

}  // namespace gui
}  // namespace yaze
