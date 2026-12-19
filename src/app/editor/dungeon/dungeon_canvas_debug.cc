#include "dungeon_canvas_viewer.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "dungeon_coordinates.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/editor_dungeon_state.h"

namespace yaze::editor {

namespace {

constexpr int kThievesTownEastAtticRoomId = 0x65;

}  // namespace

void DungeonCanvasViewer::DrawPersistentDebugWindows(int room_id) {
  if (!rooms_ || !rom_ || !rom_->is_loaded()) {
    return;
  }

  auto& room = (*rooms_)[room_id];
  if (show_room_debug_info_) {
    DrawRoomDebugWindow(room, room_id);
  }
  if (show_texture_debug_) {
    DrawTextureDebugWindow(room, room_id);
  }
  if (show_layer_info_) {
    DrawLayerInfoWindow(room_id);
  }
}

void DungeonCanvasViewer::DrawRoomDebugWindow(zelda3::Room& room, int room_id) {
  ImGui::SetNextWindowPos(
      ImVec2(canvas_.zero_point().x + 10, canvas_.zero_point().y + 10),
      ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(300, 0), ImGuiCond_FirstUseEver);
  if (ImGui::Begin("Room Debug Info", &show_room_debug_info_,
                   ImGuiWindowFlags_NoCollapse)) {
    ImGui::Text(tr("Room: 0x%03X (%d)"), room_id, room_id);
    ImGui::Separator();
    ImGui::Text(tr("Graphics"));
    ImGui::Text(tr("  Blockset: 0x%02X"), room.blockset());
    ImGui::Text(tr("  Palette: 0x%02X"), room.palette());
    ImGui::Text(tr("  Layout: 0x%02X"), room.layout_id());
    ImGui::Text(tr("  Spriteset: 0x%02X"), room.spriteset());
    ImGui::Separator();
    ImGui::Text(tr("Content"));
    ImGui::Text(tr("  Objects: %zu"), room.GetTileObjects().size());
    ImGui::Text(tr("  Sprites: %zu"), room.GetSprites().size());
    ImGui::Separator();
    ImGui::Text(tr("Buffers"));
    auto& bg1 = room.bg1_buffer().bitmap();
    auto& bg2 = room.bg2_buffer().bitmap();
    ImGui::Text(tr("  BG1: %dx%d %s"), bg1.width(), bg1.height(),
                bg1.texture() ? "(has texture)" : "(NO TEXTURE)");
    ImGui::Text(tr("  BG2: %dx%d %s"), bg2.width(), bg2.height(),
                bg2.texture() ? "(has texture)" : "(NO TEXTURE)");
    ImGui::Separator();
    ImGui::Text(tr("Layers (4-way)"));
    auto& layer_mgr = GetRoomLayerManager(room_id);
    bool bg1l = layer_mgr.IsLayerVisible(zelda3::LayerType::BG1_Layout);
    bool bg1o = layer_mgr.IsLayerVisible(zelda3::LayerType::BG1_Objects);
    bool bg2l = layer_mgr.IsLayerVisible(zelda3::LayerType::BG2_Layout);
    bool bg2o = layer_mgr.IsLayerVisible(zelda3::LayerType::BG2_Objects);
    if (ImGui::Checkbox(tr("BG1 Layout"), &bg1l)) {
      layer_mgr.SetLayerVisible(zelda3::LayerType::BG1_Layout, bg1l);
    }
    if (ImGui::Checkbox(tr("BG1 Objects"), &bg1o)) {
      layer_mgr.SetLayerVisible(zelda3::LayerType::BG1_Objects, bg1o);
    }
    if (ImGui::Checkbox(tr("BG2 Layout"), &bg2l)) {
      layer_mgr.SetLayerVisible(zelda3::LayerType::BG2_Layout, bg2l);
    }
    if (ImGui::Checkbox(tr("BG2 Objects"), &bg2o)) {
      layer_mgr.SetLayerVisible(zelda3::LayerType::BG2_Objects, bg2o);
    }
    int blend = static_cast<int>(
        layer_mgr.GetLayerBlendMode(zelda3::LayerType::BG2_Layout));
    if (ImGui::SliderInt(tr("BG2 Blend"), &blend, 0, 4)) {
      layer_mgr.SetLayerBlendMode(zelda3::LayerType::BG2_Layout,
                                  static_cast<zelda3::LayerBlendMode>(blend));
      layer_mgr.SetLayerBlendMode(zelda3::LayerType::BG2_Objects,
                                  static_cast<zelda3::LayerBlendMode>(blend));
    }

    ImGui::Separator();
    ImGui::Text(tr("Layout Override"));
    bool enable_override = (layout_override_ >= 0);
    if (ImGui::Checkbox(tr("Enable Override"), &enable_override)) {
      layout_override_ =
          enable_override ? (layout_override_ >= 0 ? layout_override_ : 0) : -1;
    }
    if (layout_override_ >= 0) {
      ImGui::SliderInt(tr("Layout ID"), &layout_override_, 0, 7);
    }

    ImGui::Separator();
    ImGui::Text(tr("Preview State"));
    if (auto* editor_state =
            dynamic_cast<zelda3::EditorDungeonState*>(room.GetDungeonState());
        editor_state != nullptr) {
      bool preview_state_changed = false;

      bool water_face_active = editor_state->IsWaterFaceActive(room_id);
      if (ImGui::Checkbox(tr("Water Face Active"), &water_face_active)) {
        editor_state->SetWaterFaceActive(room_id, water_face_active);
        preview_state_changed = true;
      }

      bool dam_floodgate_open = editor_state->IsDamFloodgateOpen(room_id);
      if (ImGui::Checkbox(tr("Dam Floodgate Open"), &dam_floodgate_open)) {
        editor_state->SetDamFloodgateOpen(room_id, dam_floodgate_open);
        preview_state_changed = true;
      }

      bool wall_moved = editor_state->IsWallMoved(room_id);
      if (ImGui::Checkbox(tr("Moving Wall Shifted"), &wall_moved)) {
        editor_state->SetWallMoved(room_id, wall_moved);
        preview_state_changed = true;
      }

      bool floor_bombed = editor_state->IsFloorBombable(room_id);
      if (ImGui::Checkbox(tr("Bombed Floor Open"), &floor_bombed)) {
        editor_state->SetFloorBombable(room_id, floor_bombed);
        preview_state_changed = true;
      }

      // FF1 in Blind's room reads room 0x065's persisted attic-floor flag,
      // not the current room's flag.
      bool blind_light_active =
          editor_state->IsFloorBombable(kThievesTownEastAtticRoomId);
      if (ImGui::Checkbox(tr("East Attic Open / Blind Light"),
                          &blind_light_active)) {
        editor_state->SetFloorBombable(kThievesTownEastAtticRoomId,
                                       blind_light_active);
        preview_state_changed = true;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr(
            "Object FF1 uses the persisted bombed-floor flag for room 0x065, "
            "even when previewed in Blind's room."));
      }

      bool rupee_floor_cleared = editor_state->IsRupeeFloorCleared(room_id);
      if (ImGui::Checkbox(tr("Rupee Floor Cleared"), &rupee_floor_cleared)) {
        editor_state->SetRupeeFloorCleared(room_id, rupee_floor_cleared);
        preview_state_changed = true;
      }

      if (ImGui::Button(tr("Reset Preview State"))) {
        editor_state->Reset();
        preview_state_changed = true;
      }

      if (preview_state_changed) {
        room.ReloadGraphics(current_entrance_blockset_);
      }
    } else {
      ImGui::TextDisabled(
          tr("Preview state controls require EditorDungeonState."));
    }

    if (show_object_bounds_) {
      ImGui::Separator();
      ImGui::Text(tr("Object Outline Filters"));
      ImGui::Text(tr("By Type:"));
      ImGui::Checkbox(tr("Type 1"),
                      &object_outline_toggles_.show_type1_objects);
      ImGui::Checkbox(tr("Type 2"),
                      &object_outline_toggles_.show_type2_objects);
      ImGui::Checkbox(tr("Type 3"),
                      &object_outline_toggles_.show_type3_objects);
      ImGui::Text(tr("By Stored Placement:"));
      ImGui::Checkbox(tr("Primary / Upper layer (BG1)"),
                      &object_outline_toggles_.show_layer0_objects);
      ImGui::Checkbox(tr("BG2 overlay / Lower layer (BG2)"),
                      &object_outline_toggles_.show_layer1_objects);
      ImGui::Checkbox(tr("BG1 overlay (room stream only)"),
                      &object_outline_toggles_.show_layer2_objects);
    }
  }
  ImGui::End();
}

void DungeonCanvasViewer::DrawTextureDebugWindow(zelda3::Room& room,
                                                 int room_id) {
  ImGui::SetNextWindowPos(
      ImVec2(canvas_.zero_point().x + 320, canvas_.zero_point().y + 10),
      ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(250, 0), ImGuiCond_FirstUseEver);
  if (ImGui::Begin("Texture Debug", &show_texture_debug_,
                   ImGuiWindowFlags_NoCollapse)) {
    auto& bg1 = room.bg1_buffer().bitmap();
    auto& bg2 = room.bg2_buffer().bitmap();

    auto ensure_bitmap_texture = [this](gfx::Bitmap& bitmap) {
      if (!renderer_ || !bitmap.is_active() || bitmap.width() <= 0) {
        return;
      }
      if (!bitmap.texture()) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, &bitmap);
      } else if (bitmap.modified()) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::UPDATE, &bitmap);
      }
    };

    ensure_bitmap_texture(bg1);
    ensure_bitmap_texture(bg2);
    if (renderer_) {
      gfx::Arena::Get().ProcessTextureQueue(renderer_);
    }

    ImGui::Text(tr("BG1 Bitmap"));
    ImGui::Text(tr("  Size: %dx%d"), bg1.width(), bg1.height());
    ImGui::Text(tr("  Active: %s"), bg1.is_active() ? "YES" : "NO");
    ImGui::Text(tr("  Texture: 0x%p"), bg1.texture());
    ImGui::Text(tr("  Modified: %s"), bg1.modified() ? "YES" : "NO");

    if (bg1.texture()) {
      ImGui::Text(tr("  Preview:"));
      ImGui::Image((ImTextureID)(intptr_t)bg1.texture(), ImVec2(128, 128));
    }

    ImGui::Separator();
    ImGui::Text(tr("BG2 Bitmap"));
    ImGui::Text(tr("  Size: %dx%d"), bg2.width(), bg2.height());
    ImGui::Text(tr("  Active: %s"), bg2.is_active() ? "YES" : "NO");
    ImGui::Text(tr("  Texture: 0x%p"), bg2.texture());
    ImGui::Text(tr("  Modified: %s"), bg2.modified() ? "YES" : "NO");

    if (bg2.texture()) {
      ImGui::Text(tr("  Preview:"));
      ImGui::Image((ImTextureID)(intptr_t)bg2.texture(), ImVec2(128, 128));
    }
  }
  ImGui::End();
}

void DungeonCanvasViewer::DrawLayerInfoWindow(int room_id) {
  ImGui::SetNextWindowPos(
      ImVec2(canvas_.zero_point().x + 580, canvas_.zero_point().y + 10),
      ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(220, 0), ImGuiCond_FirstUseEver);
  if (ImGui::Begin("Layer Info", &show_layer_info_,
                   ImGuiWindowFlags_NoCollapse)) {
    ImGui::Text(tr("Canvas Scale: %.2f"), canvas_.global_scale());
    ImGui::Text(tr("Canvas Size: %.0fx%.0f"), canvas_.width(),
                canvas_.height());
    auto& layer_mgr = GetRoomLayerManager(room_id);
    ImGui::Separator();
    ImGui::Text(tr("Layer Visibility (4-way):"));

    for (int i = 0; i < 4; ++i) {
      auto layer = static_cast<zelda3::LayerType>(i);
      bool visible = layer_mgr.IsLayerVisible(layer);
      auto blend = layer_mgr.GetLayerBlendMode(layer);
      ImGui::Text("  %s: %s (%s)",
                  zelda3::RoomLayerManager::GetLayerName(layer),
                  visible ? "VISIBLE" : "hidden",
                  zelda3::RoomLayerManager::GetBlendModeName(blend));
    }

    ImGui::Separator();
    ImGui::Text(tr("Draw Order:"));
    auto draw_order = layer_mgr.GetDrawOrder();
    for (int i = 0; i < 4; ++i) {
      ImGui::Text("  %d: %s", i + 1,
                  zelda3::RoomLayerManager::GetLayerName(draw_order[i]));
    }
    ImGui::Text(tr("BG2 On Top: %s"), layer_mgr.IsBG2OnTop() ? "YES" : "NO");
  }
  ImGui::End();
}

const std::vector<zelda3::DungeonLayoutLintFinding>&
DungeonCanvasViewer::GetRoomLayoutLints(const zelda3::Room& room, int room_id) {
  uint64_t fp = 14695981039346656037ull;
  auto mix = [&fp](uint64_t v) {
    fp ^= v;
    fp *= 1099511628211ull;
  };
  mix(static_cast<uint64_t>(room_id));
  mix(static_cast<uint64_t>(room.layout_id()));
  const auto& objs = room.GetTileObjects();
  mix(static_cast<uint64_t>(objs.size()));
  for (const auto& obj : objs) {
    mix(static_cast<uint64_t>(static_cast<uint16_t>(obj.id_)));
    mix((static_cast<uint64_t>(obj.x_) << 24) |
        (static_cast<uint64_t>(obj.y_) << 16) |
        (static_cast<uint64_t>(obj.size_) << 8) |
        static_cast<uint64_t>(obj.GetLayerValue() & 0xFF));
  }
  if (layout_lint_cache_.room_id != room_id ||
      layout_lint_cache_.fingerprint != fp) {
    layout_lint_cache_.room_id = room_id;
    layout_lint_cache_.fingerprint = fp;
    layout_lint_cache_.findings =
        zelda3::RunDungeonRoomLayoutLints(rom_, room, room_id);
    if (focused_layout_lint_index_.has_value() &&
        *focused_layout_lint_index_ >= layout_lint_cache_.findings.size()) {
      focused_layout_lint_index_.reset();
    }
  }
  return layout_lint_cache_.findings;
}

void DungeonCanvasViewer::DrawRoomCanvasOverlays(const gui::CanvasRuntime& rt,
                                                 zelda3::Room& room,
                                                 int room_id) {
  const DungeonCanvasTransform transform(rt.canvas_p0, rt.scrolling, rt.scale);
  const ImVec2 room_origin = transform.room_origin_screen();
  const float scale = transform.scale();

  if (show_object_bounds_) {
    DrawObjectPositionOutlines(rt, room);
  }

  if (show_layout_lint_overlay_) {
    const auto& findings = GetRoomLayoutLints(room, room_id);
    if (!findings.empty()) {
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      for (size_t i = 0; i < findings.size(); ++i) {
        const auto& f = findings[i];
        if (!f.has_tile_target) {
          continue;
        }
        const bool is_focused = focused_layout_lint_index_.has_value() &&
                                *focused_layout_lint_index_ == i;
        const auto base_col =
            f.is_error ? theme.agent.status_error : theme.agent.status_warning;
        const ImU32 fill_col = ImGui::GetColorU32(gui::ConvertColorToImVec4(
            base_col.WithAlpha(is_focused ? 0.34f : 0.18f)));
        const ImU32 border_col = ImGui::GetColorU32(gui::ConvertColorToImVec4(
            base_col.WithAlpha(is_focused ? 1.0f : 0.85f)));
        const float px = static_cast<float>(f.tile_x) * 8.0f * scale;
        const float py = static_cast<float>(f.tile_y) * 8.0f * scale;
        const float box_sz = 16.0f * scale;
        const ImVec2 p0(room_origin.x + px, room_origin.y + py);
        const ImVec2 p1(p0.x + box_sz, p0.y + box_sz);
        draw_list->AddRectFilled(p0, p1, fill_col);
        draw_list->AddRect(p0, p1, border_col, 0.0f, is_focused ? 2.5f : 1.5f);
        const std::string tag = absl::StrFormat("!%zu", i + 1);
        draw_list->AddText(ImVec2(p0.x + 2.0f, p0.y + 1.0f), border_col,
                           tag.c_str());
      }
    }
  }

  if (show_track_collision_overlay_) {
    DungeonRenderingHelpers::DrawTrackCollisionOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale,
        GetCollisionOverlayCache(room.id()), track_collision_config_,
        track_direction_map_enabled_, track_tile_order_, switch_tile_order_,
        show_track_collision_legend_);
  }

  if (show_custom_collision_overlay_) {
    DungeonRenderingHelpers::DrawCustomCollisionOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale, room);
  }

  if (show_water_fill_overlay_) {
    DungeonRenderingHelpers::DrawWaterFillOverlay(ImGui::GetWindowDrawList(),
                                                  room_origin, scale, room);
  }

  if (show_water_class_overlay_) {
    DrawRoomWaterClassOverlay(rt, room, /*state_preview=*/false);
  }

  if (show_camera_quadrant_overlay_) {
    DungeonRenderingHelpers::DrawCameraQuadrantOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale, room);
  }

  if (show_minecart_sprite_overlay_) {
    DungeonRenderingHelpers::DrawMinecartSpriteOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale, room,
        minecart_sprite_ids_, track_collision_config_);
  }

  if (show_track_gap_overlay_) {
    DungeonRenderingHelpers::DrawTrackGapOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale, room,
        GetCollisionOverlayCache(room.id()));
  }

  if (show_track_route_overlay_) {
    DungeonRenderingHelpers::DrawTrackRouteOverlay(
        ImGui::GetWindowDrawList(), room_origin, scale,
        GetCollisionOverlayCache(room.id()));
  }

  if (show_custom_objects_overlay_) {
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImVec2 canvas_pos = room_origin;
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const ImU32 fill_color = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.info.WithAlpha(0.25f)));
    const ImU32 border_color = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.info.WithAlpha(0.8f)));
    const ImU32 text_bg_color = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.border_shadow.WithAlpha(0.6f)));

    auto is_custom = [](int id) {
      return zelda3::CustomObjectManager::RuntimeSubtypeCountForObject(id) > 0;
    };

    for (const auto& obj : room.GetTileObjects()) {
      if (!is_custom(static_cast<int>(obj.id_))) {
        continue;
      }

      const float px = static_cast<float>(obj.x()) * 8.0f * scale;
      const float py = static_cast<float>(obj.y()) * 8.0f * scale;
      const float box_w = 16.0f * scale;
      const float box_h = 16.0f * scale;
      const ImVec2 p0(canvas_pos.x + px, canvas_pos.y + py);
      const ImVec2 p1(p0.x + box_w, p0.y + box_h);

      draw_list->AddRectFilled(p0, p1, fill_color, 2.0f);
      draw_list->AddRect(p0, p1, border_color, 2.0f, 1.5f);

      char label[32];
      std::snprintf(label, sizeof(label), "0x%02X s%d",
                    static_cast<int>(obj.id_),
                    static_cast<int>(obj.size_ & 0x1F));
      const ImVec2 text_sz = ImGui::CalcTextSize(label);
      const ImVec2 tp(p0.x + 1.0f, p0.y - text_sz.y - 1.0f);
      draw_list->AddRectFilled(
          tp, ImVec2(tp.x + text_sz.x + 2.0f, tp.y + text_sz.y), text_bg_color,
          2.0f);
      draw_list->AddText(tp, border_color, label);
    }
  }

  if (minecart_track_panel_ && !minecart_track_panel_->canvas_editing()) {
    const bool show_tracks =
        show_minecart_tracks_ || minecart_track_panel_->IsPickingCoordinates();
    const auto& tracks = minecart_track_panel_->GetTracks();
    if (show_tracks && !tracks.empty()) {
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      const ImVec2 canvas_pos = room_origin;
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      const int active_track =
          minecart_track_panel_->IsPickingCoordinates()
              ? minecart_track_panel_->GetPickingTrackIndex()
              : -1;

      for (const auto& track : tracks) {
        const auto local = MinecartLocalPosition(track);
        if (track.room_id != room_id || !local) {
          continue;
        }

        ImVec4 marker_color = theme.selection_primary;
        if (track.id == active_track) {
          marker_color = theme.agent.status_warning;
        }

        const float px = static_cast<float>(local->first + 8) * scale;
        const float py = static_cast<float>(local->second + 8) * scale;
        ImVec2 center(canvas_pos.x + px, canvas_pos.y + py);
        const float radius = 6.0f * scale;

        draw_list->AddCircleFilled(center, radius,
                                   ImGui::GetColorU32(marker_color));
        draw_list->AddCircle(center, radius + 2.0f,
                             ImGui::GetColorU32(gui::ConvertColorToImVec4(
                                 theme.border_shadow.WithAlpha(0.6f))),
                             0, 2.0f);

        std::string label = absl::StrFormat("T%d", track.id);
        draw_list->AddText(
            ImVec2(center.x + 8.0f * scale, center.y - 6.0f * scale),
            ImGui::GetColorU32(theme.text_primary), label.c_str());
      }
    }
  }

  if (show_entrance_camera_ && entrance_camera_overlay_.has_value() &&
      entrance_camera_overlay_->room_id == room_id) {
    const auto& camera = *entrance_camera_overlay_;
    const int room_base_x = (room_id & 0x0F) * 0x200;
    const int room_base_y = (room_id >> 4) * 0x200;
    const float camera_x =
        static_cast<float>(static_cast<int>(camera.camera_x) - room_base_x);
    const float camera_y =
        static_cast<float>(static_cast<int>(camera.camera_y) - room_base_y);
    const float player_x =
        static_cast<float>(static_cast<int>(camera.player_x) - room_base_x);
    const float player_y =
        static_cast<float>(static_cast<int>(camera.player_y) - room_base_y);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const auto validation = ValidateDungeonEntranceCamera(camera);
    const gui::Color diagnostic_color =
        !validation.geometry_valid()    ? theme.agent.status_error
        : !validation.matches_derived() ? theme.agent.status_warning
                                        : theme.selection_primary;
    const ImU32 camera_fill = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(diagnostic_color.WithAlpha(0.10f)));
    const ImU32 camera_border = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(diagnostic_color.WithAlpha(0.90f)));
    const ImU32 marker_color = ImGui::GetColorU32(theme.agent.status_warning);
    const ImVec2 room_max(room_origin.x + 512.0f * scale,
                          room_origin.y + 512.0f * scale);
    const ImVec2 camera_min(room_origin.x + camera_x * scale,
                            room_origin.y + camera_y * scale);
    const ImVec2 camera_max(camera_min.x + 256.0f * scale,
                            camera_min.y + 224.0f * scale);
    const ImVec2 player(room_origin.x + player_x * scale,
                        room_origin.y + player_y * scale);
    draw_list->PushClipRect(room_origin, room_max, true);
    draw_list->AddRectFilled(camera_min, camera_max, camera_fill);
    draw_list->AddRect(camera_min, camera_max, camera_border, 0.0f,
                       std::max(1.0f, 2.0f * scale));
    const float marker_radius = std::max(4.0f, 6.0f * scale);
    draw_list->AddCircleFilled(player, marker_radius, marker_color);
    draw_list->AddCircle(player, marker_radius + 2.0f,
                         ImGui::GetColorU32(gui::ConvertColorToImVec4(
                             theme.border_shadow.WithAlpha(0.8f))),
                         0, 2.0f);
    const std::string label = absl::StrFormat(
        "Entrance %02X camera · Q%02X%s", camera_overlay_entrance_slot_,
        camera.quadrant, validation.matches_derived() ? "" : " · check");
    draw_list->AddText(ImVec2(camera_min.x + 4.0f, camera_min.y + 3.0f),
                       camera_border, label.c_str());
    const std::string boundaries = absl::StrFormat(
        "N %02X/%02X  E %02X/%02X  S %02X/%02X  W %02X/%02X",
        camera.boundaries[0], camera.boundaries[1], camera.boundaries[6],
        camera.boundaries[7], camera.boundaries[2], camera.boundaries[3],
        camera.boundaries[4], camera.boundaries[5]);
    draw_list->AddText(ImVec2(camera_min.x + 4.0f,
                              camera_max.y - ImGui::GetTextLineHeight() - 3.0f),
                       camera_border, boundaries.c_str());
    draw_list->PopClipRect();
  }
}

void DungeonCanvasViewer::DrawCoordinateOverlayHud(int room_id) {
  if (!show_coordinate_overlay_ || !canvas_.IsMouseHovering()) {
    return;
  }

  // Plain locals (not structured bindings): the DrawCanvasHUD lambda below
  // captures these, which is ill-formed on clang<16 / gcc<8 (C++17).
  const DungeonCanvasTransform transform(
      canvas_.zero_point(), canvas_.scrolling(), canvas_.global_scale());
  const std::pair<int, int> tile_coords = transform.ScreenToRoomTiles(
      ImGui::GetMousePos(), dungeon_coords::kTileSize);
  const int tile_x = tile_coords.first;
  const int tile_y = tile_coords.second;
  if (tile_x < 0 || tile_x >= 64 || tile_y < 0 || tile_y >= 64) {
    return;
  }

  const int canvas_x = tile_x * 8;
  const int canvas_y = tile_y * 8;
  const std::pair<uint16_t, uint16_t> camera_coords =
      dungeon_coords::TileToCameraCoords(room_id, tile_x, tile_y);
  const uint16_t camera_x = camera_coords.first;
  const uint16_t camera_y = camera_coords.second;
  const int sprite_x = canvas_x / dungeon_coords::kSpriteTileSize;
  const int sprite_y = canvas_y / dungeon_coords::kSpriteTileSize;

  const ImVec2 mouse_pos = ImGui::GetMousePos();
  const ImVec2 overlay_pos(mouse_pos.x + 15, mouse_pos.y + 15);

  gui::DrawCanvasHUD("##CoordHUD", overlay_pos, ImVec2(0, 0), [&]() {
    ImGui::Text(tr("Tile: (%d, %d)"), tile_x, tile_y);
    ImGui::Text(tr("Pixel: (%d, %d)"), canvas_x, canvas_y);
    ImGui::Text(tr("Camera: ($%04X, $%04X)"), camera_x, camera_y);
    ImGui::Text(tr("Sprite: (%d, %d)"), sprite_x, sprite_y);
  });
}

}  // namespace yaze::editor
