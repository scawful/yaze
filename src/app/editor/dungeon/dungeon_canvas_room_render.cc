#include <algorithm>
#include <cstdio>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/d4_water_overlay.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/dungeon/oracle_mechanic_previews.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/themed_widgets.h"
#include "dungeon_canvas_viewer.h"
#include "imgui/imgui.h"

namespace yaze::editor {

namespace {

ImVec4 WithAlpha(ImVec4 color, float alpha) {
  color.w = alpha;
  return color;
}

void DrawRoomRenderFallback(const gui::CanvasRuntime& canvas_rt) {
  if (!canvas_rt.draw_list) {
    return;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float scale = std::max(canvas_rt.scale, 0.01f);
  const ImVec2 room_min(canvas_rt.canvas_p0.x + canvas_rt.scrolling.x,
                        canvas_rt.canvas_p0.y + canvas_rt.scrolling.y);
  const ImVec2 room_max(room_min.x + (512.0f * scale),
                        room_min.y + (512.0f * scale));
  const ImVec2 canvas_max(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                          canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);

  canvas_rt.draw_list->PushClipRect(canvas_rt.canvas_p0, canvas_max, true);
  canvas_rt.draw_list->AddRectFilled(
      room_min, room_max,
      ImGui::GetColorU32(WithAlpha(theme.editor_background, 0.92f)));
  canvas_rt.draw_list->AddRect(room_min, room_max,
                               ImGui::GetColorU32(theme.agent.panel_border),
                               0.0f, 1.5f);
  canvas_rt.draw_list->AddText(ImVec2(room_min.x + 12.0f, room_min.y + 12.0f),
                               ImGui::GetColorU32(theme.text_secondary),
                               "Room image pending");
  canvas_rt.draw_list->PopClipRect();
}

}  // namespace

void DungeonCanvasViewer::SyncCanvasCaptureRegion(
    const gui::CanvasRuntime& canvas_rt) {
  has_canvas_capture_region_ =
      canvas_rt.canvas_sz.x > 1.0f && canvas_rt.canvas_sz.y > 1.0f;
  if (!has_canvas_capture_region_) {
    return;
  }

  canvas_capture_x_ = static_cast<int>(canvas_rt.canvas_p0.x);
  canvas_capture_y_ = static_cast<int>(canvas_rt.canvas_p0.y);
  canvas_capture_width_ = static_cast<int>(canvas_rt.canvas_sz.x);
  canvas_capture_height_ = static_cast<int>(canvas_rt.canvas_sz.y);
}

void DungeonCanvasViewer::ConsumePendingCanvasScroll(
    const gui::CanvasRuntime& canvas_rt) {
  if (!pending_scroll_target_.has_value()) {
    return;
  }

  constexpr int kRoomPixelWidth = 512;
  constexpr int kRoomPixelHeight = 512;
  constexpr int kDungeonTileSize = 8;

  const auto [target_x, target_y] = pending_scroll_target_.value();
  float scale = canvas_.global_scale();
  if (scale <= 0.0f) {
    scale = 1.0f;
  }

  const float pixel_x = static_cast<float>(target_x * kDungeonTileSize) * scale;
  const float pixel_y = static_cast<float>(target_y * kDungeonTileSize) * scale;
  const ImVec2 view_size = canvas_rt.canvas_sz;
  const ImVec2 content_size(static_cast<float>(kRoomPixelWidth) * scale,
                            static_cast<float>(kRoomPixelHeight) * scale);

  const ImVec2 desired_scroll((view_size.x * 0.5f) - pixel_x,
                              (view_size.y * 0.5f) - pixel_y);
  canvas_.set_scrolling(
      gui::ClampScroll(desired_scroll, content_size, view_size));
  pending_scroll_target_.reset();
}

void DungeonCanvasViewer::DrawHeaderHiddenMetadataHud(int room_id) {
  // Room tags are edited in Inspect; they must not cover canvas objects.
  if (header_visible_ || !show_header_hidden_metadata_hud_) {
    return;
  }
  const auto* room = rooms_ ? rooms_->GetIfLoaded(room_id) : nullptr;
  if (!room) {
    return;
  }

  const auto label = dungeon_project_labels::GetRoomLabel(project_, room_id);
  char text1[160];
  snprintf(text1, sizeof(text1), "[%03X] %s", room_id, label.c_str());

  const auto metadata =
      absl::StrFormat("B:%02X P:%02X L:%02X S:%02X%s", room->blockset(),
                      room->palette(), room->layout_id(), room->spriteset(),
                      object_interaction_enabled_ ? "" : " RO");
  const float pad = 10.0f;
  const ImVec2 hud_pos(canvas_.zero_point().x + pad,
                       canvas_.zero_point().y + pad);
  const float content_width = std::max(ImGui::CalcTextSize(text1).x,
                                       ImGui::CalcTextSize(metadata.c_str()).x);
  const float width = std::min(
      {560.0f, canvas_.canvas_size().x - pad * 2, content_width + 16.0f});
  if (width <= 16.0f) {
    return;
  }
  const ImVec2 hud_size(width, 0);
  // A window ID must distinguish the editable and comparison viewers.
  const auto hud_id = absl::StrFormat("##MetadataHUD_%p", this);

  gui::DrawCanvasHUD(hud_id.c_str(), hud_pos, hud_size, [&]() {
    ImGui::TextWrapped("%s", text1);
    gui::TextWrapScope wrap_scope(0);
    ImGui::TextDisabled("%s", metadata.c_str());
  });
}

void DungeonCanvasViewer::PrepareRoomStateForCanvas(zelda3::Room& room,
                                                    int room_id) {
  object_interaction_.SetCurrentRoom(rooms_, room_id);

  if (!room.AreObjectsLoaded()) {
    room.LoadObjects();
  }

  if (!room.AreSpritesLoaded()) {
    room.LoadSprites();
  }

  if (!room.ArePotItemsLoaded()) {
    room.LoadPotItems();
  }

  // Existing room buffers can still be stale after palette, object, or layout
  // edits. Let Room's dirty-state-aware preparation decide whether the cached
  // graphics need to be rebuilt instead of treating an allocated BG1 surface
  // as proof that the room is current.
  if (project_wall_kits_ != nullptr) {
    project_wall_kits_->ApplyToRoom(room);
  }
  // Use the same world as the detached preview without replacing an
  // explicit named style.
  if (abyss_gbc_ != nullptr) {
    room.SetAbyssWorldPreview(abyss_gbc_->UsesAbyssWorld(room.id()));
  }
  if (animate_tiles_ && ImGui::GetCurrentContext() != nullptr) {
    constexpr float kAnimFrameSeconds = 1.0f / 6.0f;
    anim_timer_seconds_ += std::max(0.0f, ImGui::GetIO().DeltaTime);
    while (anim_timer_seconds_ >= kAnimFrameSeconds) {
      anim_timer_seconds_ -= kAnimFrameSeconds;
      manual_anim_frame_ = (manual_anim_frame_ + 1) % 3;
    }
  }
  if (room.animated_frame() != manual_anim_frame_) {
    room.SetAnimatedFrame(manual_anim_frame_);
  }
  room.PrepareForRender(current_entrance_blockset_);

  if (rom_ && rom_->is_loaded()) {
    gfx::Arena::Get().ProcessTextureQueue(renderer_);
  }
}

void DungeonCanvasViewer::HandleRoomCanvasDropTargets(zelda3::Room& room,
                                                      int room_id) {
  gui::RoomObjectDragPayload obj_drop;
  if (gui::AcceptRoomObjectDrop(room, &obj_drop)) {
    const DungeonCanvasTransform transform(
        canvas_.zero_point(), canvas_.scrolling(), canvas_.global_scale());
    auto [tile_x, tile_y] = transform.ScreenToRoomTiles(
        ImGui::GetMousePos(), dungeon_coords::kTileSize);
    if (tile_x >= 0 && tile_x < 64 && tile_y >= 0 && tile_y < 64) {
      const uint8_t object_size = obj_drop.size;
      zelda3::RoomObject new_obj(static_cast<int16_t>(obj_drop.object_id),
                                 static_cast<uint8_t>(tile_x),
                                 static_cast<uint8_t>(tile_y), object_size, 0);
      const size_t before = room.GetTileObjects().size();
      object_interaction_.entity_coordinator().tile_handler().PlaceObjectAt(
          room_id, new_obj, tile_x, tile_y);
      if (room.GetTileObjects().size() > before) {
        object_interaction_.SetSelectedObjects({before});
      }
    }
  }

  gui::SpriteDragPayload sprite_drop;
  if (gui::AcceptSpriteDrop(&sprite_drop)) {
    const DungeonCanvasTransform transform(
        canvas_.zero_point(), canvas_.scrolling(), canvas_.global_scale());
    const auto [room_x, room_y] =
        transform.ScreenToRoomPixelCoordinates(ImGui::GetMousePos());
    if (dungeon_coords::IsWithinBounds(room_x, room_y)) {
      const int sprite_x = room_x / dungeon_coords::kSpriteTileSize;
      const int sprite_y = room_y / dungeon_coords::kSpriteTileSize;
      (void)object_interaction_.entity_coordinator()
          .sprite_handler()
          .AddSpriteAt(static_cast<uint8_t>(sprite_drop.sprite_id), sprite_x,
                       sprite_y);
    }
  }
}

bool DungeonCanvasViewer::DrawMinecartCanvas(const gui::CanvasRuntime& rt,
                                             zelda3::Room& room, int room_id) {
  if (!minecart_track_panel_) {
    CancelMinecartGesture();
    return false;
  }
  auto* panel = minecart_track_panel_;
  const auto* payload = ImGui::GetDragDropPayload();
  const auto* object_drop = gui::RoomObjectDropFor(room);
  const bool palette_drag =
      (payload && payload->IsDataType(kMinecartNodeDragPayload)) ||
      (object_drop && object_drop->object_id == 0x31);
  const bool own_actor_drag =
      payload && payload->IsDataType(kMinecartNodeDragPayload) &&
      payload->DataSize == sizeof(MinecartToolPayload) &&
      static_cast<const MinecartToolPayload*>(payload->Data)->owner == panel &&
      static_cast<const MinecartToolPayload*>(payload->Data)->source_viewer ==
          this;
  if ((panel->canvas_editing() || panel->collision_stamping() ||
       panel->placement_brush()) &&
      minecart_owned_input_ && object_interaction_enabled_ &&
      !object_interaction_.mode_manager().IsSelectMode() &&
      (!palette_drag || own_actor_drag)) {
    // Choosing another placement/paint tool ends cart editing immediately.
    panel->set_canvas_editing(false);
    panel->set_collision_stamping(false);
    panel->CancelNodePlacement();
  }
  const bool owns_input =
      (panel->canvas_editing() || panel->collision_stamping() ||
       panel->placement_brush() || palette_drag) &&
      object_interaction_enabled_ && !header_read_only();
  if (owns_input && !minecart_owned_input_) {
    object_interaction_.HandleMouseRelease();
    object_interaction_.CancelPlacement();
    object_interaction_.mode_manager().CancelCurrentMode();
    object_interaction_.ClearSelection();
    object_interaction_.entity_coordinator().ClearAllEntitySelections();
  }
  minecart_owned_input_ = owns_input;
  if (!owns_input) {
    CancelMinecartGesture();
    return false;
  }
  if (DrawMinecartNodePlacement(rt, room, room_id)) {
    CancelMinecartGesture();
    show_custom_collision_overlay_ = true;
    return true;
  }
  const auto brush = panel->placement_brush();
  if (panel->collision_stamping() || (brush && brush->collision_only)) {
    minecart_canvas_tool_.Cancel();
    if (room_canvas_shortcut_focus_ && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      panel->set_collision_stamping(false);
      panel->CancelNodePlacement();
      minecart_collision_tool_.Cancel();
      return true;
    }
    show_custom_collision_overlay_ = true;
    minecart_collision_tool_.Draw(
        rt, room.custom_collision(), room_id,
        brush ? brush->collision : panel->collision_stamp_value(),
        brush ? brush->size : panel->collision_stamp_size(),
        panel->collision_stamp_callback());
    return true;
  }
  minecart_collision_tool_.Cancel();
  const MinecartCanvasBinding binding{
      .tracks = panel->GetTracks(),
      .selected = panel->selected_track(),
      .picking = panel->GetPickingTrackIndex(),
      .revision = panel->canvas_revision(),
      .enabled = panel->canvas_editing(),
      .select = [panel](int id) { panel->SelectTrack(id); },
      .move =
          [panel](const MinecartTrack& before, const MinecartTrack& after) {
            return panel->MoveCartStart(before, after);
          },
      .cancel_pick = [panel]() { panel->CancelPick(); }};
  return minecart_canvas_tool_.Draw(rt, room, room_id,
                                    object_interaction_enabled_,
                                    room_canvas_shortcut_focus_, binding);
}

bool DungeonCanvasViewer::DrawCrumbleCanvas(const gui::CanvasRuntime& rt) {
  if (!object_interaction_.mode_manager().IsSelectMode() ||
      (minecart_track_panel_ && (minecart_track_panel_->canvas_editing() ||
                                 minecart_track_panel_->collision_stamping() ||
                                 minecart_track_panel_->placement_brush()))) {
    crumble_floor_view_.Stop();
  }
  return show_crumble_floor_ &&
         crumble_floor_view_.DrawCanvas(rt, object_interaction_enabled_,
                                        room_canvas_shortcut_focus_);
}

bool DungeonCanvasViewer::DrawAnnotationCanvas(const gui::CanvasRuntime& rt) {
  // Another tool or a non-select object mode took the pointer: leave Annotate.
  if (annotation_tool_.active() &&
      (!object_interaction_.mode_manager().IsSelectMode() ||
       crumble_floor_view_.rehearsing() ||
       (minecart_track_panel_ && (minecart_track_panel_->canvas_editing() ||
                                  minecart_track_panel_->collision_stamping() ||
                                  minecart_track_panel_->placement_brush())))) {
    annotation_tool_.Stop();
  }
  const DungeonCanvasTransform transform(rt.canvas_p0, rt.scrolling, rt.scale);
  AnnotationCanvasFrame frame;
  frame.draw_list = rt.draw_list;
  frame.clip_min = rt.canvas_p0;
  frame.clip_max = {rt.canvas_p0.x + rt.canvas_sz.x,
                    rt.canvas_p0.y + rt.canvas_sz.y};
  frame.origin = transform.RoomPixelsToScreen({0.0f, 0.0f});
  frame.pixels_per_unit = core::kAnnotationRoomTilePixels * transform.scale();
  frame.hovered = rt.hovered;
  frame.shortcut_focus = room_canvas_shortcut_focus_;
  return annotation_tool_.DrawCanvas(frame, object_interaction_enabled_);
}

void DungeonCanvasViewer::DrawRoomCanvasContent(
    const gui::CanvasRuntime& canvas_rt, zelda3::Room& room, int room_id) {
  PrepareRoomStateForCanvas(room, room_id);

  const bool drew_background = DrawRoomBackgroundLayers(room_id);
  if (!drew_background) {
    DrawRoomRenderFallback(canvas_rt);
  }

  if (object_interaction_.IsMaskModeActive()) {
    DrawMaskHighlights(canvas_rt, room);
  }

  RenderEntityOverlay(canvas_rt, room);
  HandleRoomCanvasInput(canvas_rt, room, room_id);
}

void DungeonCanvasViewer::HandleRoomCanvasInput(
    const gui::CanvasRuntime& canvas_rt, zelda3::Room& room, int room_id) {
  // Annotations are a layer over the room. The Annotate tool takes the pointer
  // before any room tool and never writes room data.
  const bool annotation_owns_input = DrawAnnotationCanvas(canvas_rt);
  const bool crumble_owns_input =
      !annotation_owns_input && DrawCrumbleCanvas(canvas_rt);
  const bool ride_owns_input =
      !annotation_owns_input && !crumble_owns_input &&
      HandleMinecartRideCanvasInput(*this, canvas_rt, room, room_id);
  const bool tool_owns_input = annotation_owns_input || crumble_owns_input ||
                               ride_owns_input ||
                               DrawMinecartCanvas(canvas_rt, room, room_id);
  if (object_interaction_enabled_ && !tool_owns_input) {
    object_interaction_.HandleCanvasMouseInput();
    object_interaction_.CheckForObjectSelection();
    object_interaction_.DrawSelectionHighlights();
    object_interaction_.DrawEntitySelectionHighlights();
    object_interaction_.DrawGhostPreview();

    const auto selected = object_interaction_.GetSelectedObjectIndices();
    if (selected.size() == 1) {
      const auto& objects = room.GetTileObjects();
      const size_t idx = selected.front();
      if (idx < objects.size()) {
        const auto& obj = objects[idx];
        gui::BeginRoomObjectDragSource(static_cast<uint16_t>(obj.id_), room_id,
                                       obj.x_, obj.y_, obj.size_, &room);
      }
    }

    if (object_interaction_.HasEntitySelection()) {
      const auto sel = object_interaction_.GetSelectedEntity();
      if (sel.type == EntityType::Sprite) {
        const auto& sprites = room.GetSprites();
        if (sel.index < sprites.size()) {
          const auto& sprite = sprites[sel.index];
          gui::BeginSpriteDragSource(sprite.id(), room_id);
        }
      }
    }

    HandleTouchLongPressContextMenu(canvas_rt, room);
  }

  DrawMinecartRideCanvasOverlay(*this, canvas_rt, room, room_id);
  DrawWaterPreviewOverlay(*this, canvas_rt, room, room_id);
  if (project_ && project_->IsOracleCompatible() && canvas_rt.draw_list) {
    // Automatically preview 4-way slide stops when a $D5 Ice Block is selected.
    const auto& selected =
        object_interaction_.entity_coordinator().GetSelectedEntities();
    const auto& sprites = room.GetSprites();
    if (selected.size() == 1 && selected.front().type == EntityType::Sprite &&
        selected.front().index < sprites.size() &&
        sprites[selected.front().index].id() == 0xD5) {
      const auto* maps = mechanic_collision_.ForRoom(room);
      if (maps) {
        const size_t sel_idx = selected.front().index;
        const auto& block = sprites[sel_idx];
        const int start_tx = static_cast<int>(block.x()) * 2;
        const int start_ty = static_cast<int>(block.y()) * 2;
        std::vector<oracle_mechanics::Rect> blockers;
        for (size_t i = 0; i < sprites.size(); ++i) {
          if (i == sel_idx) {
            continue;
          }
          const uint8_t sid = sprites[i].id();
          if (sid == 0xD5 || sid == 0x1C) {
            const int bx = static_cast<int>(sprites[i].x()) * 16;
            const int by = static_cast<int>(sprites[i].y()) * 16;
            blockers.push_back({bx, by, bx + 16, by + 16});
          }
        }
        const DungeonCanvasTransform tf(canvas_rt.canvas_p0,
                                        canvas_rt.scrolling, canvas_rt.scale);
        const auto at = [&](int x, int y) {
          return tf.RoomPixelsToScreen(
              {static_cast<float>(x), static_cast<float>(y)});
        };
        auto* list = canvas_rt.draw_list;
        const ImVec2 max(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                         canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);
        list->PushClipRect(canvas_rt.canvas_p0, max, true);
        const std::span<const uint8_t> upper(maps->attributes.data(), 4096);
        constexpr int kDirs[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (const auto& d : kDirs) {
          const auto slide = oracle_mechanics::TraceIceSlide(
              upper, start_tx, start_ty, d[0], d[1], blockers);
          if (slide.steps == 0) {
            continue;
          }
          const ImU32 col =
              slide.stopped_on_switch
                  // yaze-lint: allow-color: Canvas overlay legend.
                  ? IM_COL32(72, 228, 154, 235)
                  : (slide.stopped_on_blocker
                         // yaze-lint: allow-color: Canvas overlay legend.
                         ? IM_COL32(255, 190, 92, 235)
                         // yaze-lint: allow-color: Canvas overlay legend.
                         : IM_COL32(134, 188, 255, 225));
          const ImU32 fill =
              slide.stopped_on_switch
                  // yaze-lint: allow-color: Canvas overlay legend.
                  ? IM_COL32(72, 228, 154, 48)
                  : (slide.stopped_on_blocker
                         // yaze-lint: allow-color: Canvas overlay legend.
                         ? IM_COL32(255, 190, 92, 48)
                         // yaze-lint: allow-color: Canvas overlay legend.
                         : IM_COL32(134, 188, 255, 42));
          list->AddLine(at(start_tx * 8 + 8, start_ty * 8 + 8),
                        at(slide.stop_tx * 8 + 8, slide.stop_ty * 8 + 8), col,
                        2.0f);
          const ImVec2 b0 = at(slide.stop_tx * 8, slide.stop_ty * 8);
          const ImVec2 b1 = at(slide.stop_tx * 8 + 16, slide.stop_ty * 8 + 16);
          list->AddRectFilled(b0, b1, fill);
          list->AddRect(b0, b1, col, 0.0f, 1.5f);
        }
        list->PopClipRect();
      }
    }
  }
  if (project_ && project_->IsOracleCompatible() && canvas_rt.draw_list) {
    const auto& mech = oracle_mechanics::GetSharedOverlayState();
    const bool draw_room = mech.show_room_mechanics &&
                           oracle_mechanics::SupportsRoomOverlay(room_id);
    if (draw_room || mech.show_gust_guide) {
      const DungeonCanvasTransform tf(canvas_rt.canvas_p0, canvas_rt.scrolling,
                                      canvas_rt.scale);
      const auto at = [&](int x, int y) {
        return tf.RoomPixelsToScreen(
            {static_cast<float>(x), static_cast<float>(y)});
      };
      auto* list = canvas_rt.draw_list;
      const ImVec2 max(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                       canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);
      list->PushClipRect(canvas_rt.canvas_p0, max, true);
      if (draw_room) {
        std::vector<oracle_mechanics::MechanicMarker> markers;
        if (oracle_mechanics::IsShipSomariaRoom(room_id)) {
          const auto* maps = mechanic_collision_.ForRoom(room);
          const std::span<const uint8_t> upper =
              maps ? std::span<const uint8_t>(maps->attributes.data(), 4096)
                   : std::span<const uint8_t>{};
          const auto st = oracle_mechanics::InspectShipC3Plate(
              upper, static_cast<int>(room.tag1()),
              static_cast<int>(room.tag2()));
          markers =
              oracle_mechanics::ShipC3Markers(st.plate_cells_ok, st.tags_ok);
        } else {
          markers = oracle_mechanics::GlaciaGateMarkers(
              room_id, static_cast<int>(room.tag1()),
              static_cast<int>(room.tag2()));
        }
        for (const auto& m : markers) {
          const ImU32 col =
              m.is_warning
                  // yaze-lint: allow-color: Canvas overlay legend.
                  ? IM_COL32(255, 190, 92, 235)
                  : (m.is_trigger
                         // yaze-lint: allow-color: Canvas overlay legend.
                         ? IM_COL32(72, 228, 154, 235)
                         // yaze-lint: allow-color: Canvas overlay legend.
                         : IM_COL32(134, 188, 255, 220));
          const ImU32 fill =
              m.is_warning
                  // yaze-lint: allow-color: Canvas overlay legend.
                  ? IM_COL32(255, 190, 92, 48)
                  : (m.is_trigger
                         // yaze-lint: allow-color: Canvas overlay legend.
                         ? IM_COL32(72, 228, 154, 52)
                         // yaze-lint: allow-color: Canvas overlay legend.
                         : IM_COL32(134, 188, 255, 42));
          const ImVec2 p0 = at(m.rect.left, m.rect.top);
          const ImVec2 p1 = at(m.rect.right, m.rect.bottom);
          list->AddRectFilled(p0, p1, fill);
          list->AddRect(p0, p1, col, 0.0f, 1.5f);
          const ImVec2 sz = ImGui::CalcTextSize(m.label.c_str());
          const ImVec2 lp(
              p0.x, std::max(canvas_rt.canvas_p0.y + 2.0f, p0.y - sz.y - 3.0f));
          list->AddRectFilled({lp.x - 2.0f, lp.y - 1.0f},
                              {lp.x + sz.x + 2.0f, lp.y + sz.y + 1.0f},
                              ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
          list->AddText(lp, col, m.label.c_str());
        }
      }
      if (mech.show_gust_guide && canvas_rt.hovered) {
        const auto [px, py] =
            tf.ScreenToRoomPixelCoordinates(ImGui::GetMousePos());
        if (px >= 0 && py >= 0 && px < 512 && py < 512) {
          const auto cone = oracle_mechanics::GustJarReachRect(
              px - 8, py - 8, mech.gust_tier, mech.gust_dir);
          const ImVec2 c0 = at(std::max(0, cone.left), std::max(0, cone.top));
          const ImVec2 c1 =
              at(std::min(512, cone.right), std::min(512, cone.bottom));
          // yaze-lint: allow-color: Canvas overlay legend.
          list->AddRectFilled(c0, c1, IM_COL32(140, 232, 255, 42));
          // yaze-lint: allow-color: Canvas overlay legend.
          list->AddRect(c0, c1, IM_COL32(140, 232, 255, 220), 0.0f, 1.5f);
          const std::string tag =
              absl::StrFormat("Gust T%d: %dpx", mech.gust_tier,
                              oracle_mechanics::GustJarReachPx(mech.gust_tier));
          const ImVec2 tsz = ImGui::CalcTextSize(tag.c_str());
          list->AddRectFilled({c0.x, c0.y - tsz.y - 3.0f},
                              {c0.x + tsz.x + 4.0f, c0.y - 1.0f},
                              ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
          list->AddText({c0.x + 2.0f, c0.y - tsz.y - 2.0f},
                        // yaze-lint: allow-color: Canvas overlay legend.
                        IM_COL32(180, 244, 255, 255), tag.c_str());
        }
      }
      list->PopClipRect();
    }
  }

  if (object_interaction_enabled_ && !tool_owns_input) {
    HandleRoomCanvasDropTargets(room, room_id);
  }
}

}  // namespace yaze::editor
