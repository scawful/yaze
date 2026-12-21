// Room-state switcher and read-only state preview for the dungeon canvas.
//
// A room state (for example drained or flooded) comes from the project's
// room-state manifest. The canvas shows it as a second, detached room; the
// saved room is never drawn into, edited, or marked dirty while a state shows.

#include <algorithm>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/inspectors/minecart_ride_gestures.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/resource/bitmap_texture_queue.h"
#include "app/gui/core/theme_manager.h"
#include "dungeon_canvas_viewer.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

constexpr zelda3::WaterCellClass kLegendClasses[] = {
    zelda3::WaterCellClass::kShallow,
    zelda3::WaterCellClass::kDeep,
    zelda3::WaterCellClass::kDive,
    zelda3::WaterCellClass::kUnknownWater,
};

ImU32 PackRgbaU32(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return (static_cast<ImU32>(a) << IM_COL32_A_SHIFT) |
         (static_cast<ImU32>(b) << IM_COL32_B_SHIFT) |
         (static_cast<ImU32>(g) << IM_COL32_G_SHIFT) |
         (static_cast<ImU32>(r) << IM_COL32_R_SHIFT);
}

ImU32 WaterClassColor(zelda3::WaterCellClass cell_class) {
  const zelda3::WaterCellClassRgba tint =
      zelda3::WaterCellClassTint(cell_class);
  return PackRgbaU32(tint.r, tint.g, tint.b, tint.a);
}

std::string StateDisplayName(const zelda3::RoomStateDefinition& state) {
  return state.label.empty()
             ? state.name
             : absl::StrFormat("%s (%s)", state.label, state.name);
}

}  // namespace

void DungeonCanvasViewer::DrawRoomStateSwitcher(int room_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 status_error = gui::ConvertColorToImVec4(theme.error);
  const ImVec4 status_warning = gui::ConvertColorToImVec4(theme.warning);
  if (!room_state_preview_.manifest_error().empty()) {
    ImGui::SameLine();
    ImGui::TextColored(status_error, "%s", tr("Room states: manifest error"));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s\n%s",
                        room_state_preview_.manifest_path().string().c_str(),
                        room_state_preview_.manifest_error().c_str());
    }
    return;
  }
  const zelda3::RoomStateSet* states = room_state_preview_.StatesFor(room_id);
  if (states == nullptr) {
    return;  // Most rooms have no states and show no control.
  }

  const std::string selected(room_state_preview_.selected_state(room_id));
  const std::string saved_label = tr("Saved room (editable)");
  const zelda3::RoomStateDefinition* selected_state =
      selected.empty() ? nullptr : states->FindState(selected);
  const std::string current =
      selected_state == nullptr
          ? saved_label
          : absl::StrFormat("%s - %s", StateDisplayName(*selected_state),
                            tr("preview"));

  // Selecting inside the combo would rebuild the preview mid-list; apply the
  // choice after the combo closes.
  bool has_choice = false;
  std::string choice;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
  if (ImGui::BeginCombo("##RoomState", current.c_str())) {
    if (ImGui::Selectable(saved_label.c_str(), selected.empty())) {
      has_choice = true;
      choice.clear();
    }
    for (const auto& state : states->states) {
      ImGui::PushID(state.name.c_str());
      const std::string label = absl::StrFormat(
          "%s - %s", StateDisplayName(state), tr("preview, not editable"));
      if (ImGui::Selectable(label.c_str(), state.name == selected)) {
        has_choice = true;
        choice = state.name;
      }
      if (ImGui::IsItemHovered()) {
        std::string tip = absl::StrFormat(
            "%s: %s\n%s: %s\n%s: %s", tr("When"),
            DescribeRoomStateConditions(state), tr("Objects"),
            DescribeRoomStateSource(state.objects), tr("Collision"),
            DescribeRoomStateSource(state.collision));
        if (!state.note.empty()) {
          tip += "\n" + state.note;
        }
        ImGui::SetTooltip("%s", tip.c_str());
      }
      ImGui::PopID();
    }
    ImGui::EndCombo();
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s\n%s", tr("Room states from the project manifest"),
                      room_state_preview_.manifest_path().string().c_str());
  }
  if (has_choice) {
    SelectRoomState(room_id, choice);
  }

  ImGui::SameLine();
  ImGui::Checkbox(tr("Water classes"), &show_water_class_overlay_);

  if (room_state_preview_.previewing(room_id)) {
    ImGui::SameLine();
    ImGui::TextColored(status_warning, "%s", tr("Preview, not editable"));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "%s", room_state_preview_.objects_match_saved()
                    ? tr("This state's objects are the saved room's objects. "
                         "Switch to the saved room to edit them.")
                    : tr("This state's objects come from its own file, not "
                         "from the saved room. Editing the saved room does "
                         "not change this state."));
    }
  }
  const std::string_view error = room_state_preview_.select_error(room_id);
  if (!error.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(status_error, "%s", std::string(error).c_str());
  }
}

void DungeonCanvasViewer::SelectRoomState(int room_id,
                                          const std::string& state_name) {
  preview_composite_output_.Retire();
  const absl::Status status = room_state_preview_.Select(room_id, state_name);
  if (!status.ok() || state_name.empty()) {
    return;  // The saved room shows; a failure is kept for the switcher.
  }
  // The preview is not the saved room, so nothing may stay armed against it.
  object_interaction_.HandleMouseRelease();
  object_interaction_.CancelPlacement();
  object_interaction_.mode_manager().CancelCurrentMode();
  object_interaction_.ClearSelection();
  object_interaction_.entity_coordinator().ClearAllEntitySelections();
  CancelMinecartGesture();
  CancelRideTool(minecart_ride_state_);
  crumble_floor_view_.Stop();
  if (minecart_track_panel_) {
    minecart_track_panel_->set_canvas_editing(false);
    minecart_track_panel_->set_collision_stamping(false);
    minecart_track_panel_->CancelNodePlacement();
  }
}

void DungeonCanvasViewer::DrawRoomStatePreviewContent(
    const gui::CanvasRuntime& rt, int room_id) {
  const zelda3::Room* saved =
      rooms_ ? rooms_->GetIfMaterialized(room_id) : nullptr;
  const uint8_t entrance_blockset = saved != nullptr
                                        ? saved->render_entrance_blockset()
                                        : current_entrance_blockset_;
  zelda3::Room* preview =
      room_state_preview_.PreviewRoom(room_id, entrance_blockset);
  if (preview == nullptr) {
    return;  // The selection was dropped this frame; the saved room is next.
  }
  if (preview_composite_generation_ !=
      room_state_preview_.preview_generation()) {
    // The composite caches by room address, and a rebuilt preview room can
    // reuse the old address.
    preview_composite_output_.Retire();
    preview_composite_generation_ = room_state_preview_.preview_generation();
  }
  if (!preview->ArePotItemsLoaded()) {
    preview->LoadPotItems();
  }
  // The detached room replaces the object stream, but still uses the
  // project's wall kit and world selection. Refresh cached previews too.
  if (project_wall_kits_ != nullptr) {
    project_wall_kits_->ApplyToRoom(*preview);
  }
  if (abyss_gbc_ != nullptr) {
    preview->SetAbyssWorldPreview(abyss_gbc_->UsesAbyssWorld(preview->id()));
  }
  preview->PrepareForRender(entrance_blockset);

  gfx::Bitmap& composite =
      preview_composite_output_.Prepare(*preview, GetRoomLayerManager(room_id));
  if (composite.is_active() && composite.width() > 0) {
    gfx::EnsureCompositeBitmapTextureQueued(composite);
    gfx::Arena::Get().ProcessTextureQueue(renderer_);
    if (composite.texture()) {
      canvas_.DrawBitmap(composite, 0, 0, canvas_.global_scale(), 255);
    }
  }

  RenderEntityOverlay(rt, *preview);
  if (show_water_class_overlay_) {
    DrawRoomWaterClassOverlay(rt, *preview, /*state_preview=*/true);
  }

  if (rt.draw_list == nullptr) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 status_warning = gui::ConvertColorToImVec4(theme.warning);
  const std::string badge = absl::StrFormat(
      "%s: %s - %s", tr("PREVIEW"), room_state_preview_.selected_state(room_id),
      tr("not editable"));
  const ImVec2 text_size = ImGui::CalcTextSize(badge.c_str());
  const ImVec2 badge_min(rt.canvas_p0.x + 8.0f, rt.canvas_p0.y + 8.0f);
  const ImVec2 badge_max(badge_min.x + text_size.x + 12.0f,
                         badge_min.y + text_size.y + 8.0f);
  const auto& badge_theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 badge_bg = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(badge_theme.popup_bg.WithAlpha(0.86f)));
  rt.draw_list->AddRectFilled(badge_min, badge_max, badge_bg, 4.0f);
  rt.draw_list->AddRect(badge_min, badge_max,
                        ImGui::GetColorU32(status_warning), 4.0f);
  rt.draw_list->AddText(ImVec2(badge_min.x + 6.0f, badge_min.y + 4.0f),
                        ImGui::GetColorU32(status_warning), badge.c_str());
}

void DungeonCanvasViewer::DrawRoomWaterClassOverlay(
    const gui::CanvasRuntime& rt, const zelda3::Room& room,
    bool state_preview) {
  if (rt.draw_list == nullptr) {
    return;
  }
  const RoomWaterView* view =
      room_state_preview_.WaterView(room, state_preview);
  if (view == nullptr) {
    return;
  }
  const DungeonCanvasTransform transform(rt.canvas_p0, rt.scrolling, rt.scale);
  const ImVec2 origin = transform.room_origin_screen();
  const float tile = 8.0f * transform.scale();
  const ImVec2 canvas_max(rt.canvas_p0.x + rt.canvas_sz.x,
                          rt.canvas_p0.y + rt.canvas_sz.y);
  rt.draw_list->PushClipRect(rt.canvas_p0, canvas_max, true);

  constexpr int kMapWidth = 64;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 state_outline = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.90f)));
  for (int y = 0; y < kMapWidth; ++y) {
    for (int x = 0; x < kMapWidth; ++x) {
      const int cell = y * kMapWidth + x;
      const zelda3::WaterCellClass cell_class = view->classes.cells[cell];
      // The state's own collision list wrote this cell on either map.
      const bool state_written =
          view->collision.state_written[cell] ||
          view->collision.state_written[zelda3::kCollisionMapTiles + cell];
      if (cell_class == zelda3::WaterCellClass::kDry && !state_written) {
        continue;
      }
      const ImVec2 min(origin.x + x * tile, origin.y + y * tile);
      const ImVec2 max(min.x + tile, min.y + tile);
      if (cell_class != zelda3::WaterCellClass::kDry) {
        rt.draw_list->AddRectFilled(min, max, WaterClassColor(cell_class));
      }
      if (state_written) {
        rt.draw_list->AddRect(min, max, state_outline);
      }
    }
  }

  // Legend: one row per class the collision can say, with its cell count.
  // "unknown" is water-related collision this tool does not classify.
  const float line = ImGui::GetTextLineHeightWithSpacing();
  const float swatch = ImGui::GetTextLineHeight();
  const ImVec2 legend_min(rt.canvas_p0.x + 8.0f,
                          rt.canvas_p0.y + 8.0f + (state_preview ? 34.0f : 0));
  const float legend_width = ImGui::GetFontSize() * 11.0f;
  const ImVec2 legend_max(
      legend_min.x + legend_width,
      legend_min.y + line * std::size(kLegendClasses) + 8.0f);
  const ImVec4 legend_bg_vec =
      gui::ConvertColorToImVec4(theme.popup_bg.WithAlpha(0.86f));
  const ImU32 legend_bg = ImGui::ColorConvertFloat4ToU32(legend_bg_vec);
  const ImU32 legend_ink = ImGui::ColorConvertFloat4ToU32(gui::TextColorForFill(
      legend_bg_vec, gui::ConvertColorToImVec4(theme.text_primary),
      gui::ConvertColorToImVec4(theme.background)));
  rt.draw_list->AddRectFilled(legend_min, legend_max, legend_bg, 4.0f);
  float row_y = legend_min.y + 4.0f;
  for (const zelda3::WaterCellClass cell_class : kLegendClasses) {
    const zelda3::WaterCellClassRgba tint =
        zelda3::WaterCellClassTint(cell_class);
    const ImVec2 swatch_min(legend_min.x + 6.0f, row_y);
    rt.draw_list->AddRectFilled(
        swatch_min, ImVec2(swatch_min.x + swatch, swatch_min.y + swatch),
        PackRgbaU32(tint.r, tint.g, tint.b, 255));
    const std::string row =
        absl::StrFormat("%s %d", zelda3::WaterCellClassName(cell_class),
                        view->classes.count(cell_class));
    rt.draw_list->AddText(ImVec2(swatch_min.x + swatch + 6.0f, row_y),
                          legend_ink, row.c_str());
    row_y += line;
  }
  rt.draw_list->PopClipRect();
}

}  // namespace yaze::editor
