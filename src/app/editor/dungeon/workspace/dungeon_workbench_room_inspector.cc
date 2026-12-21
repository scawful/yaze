#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_property_controls.h"
#include "app/editor/dungeon/dungeon_room_selector.h"
#include "app/editor/dungeon/inspectors/dungeon_chest_editor.h"
#include "app/editor/dungeon/inspectors/dungeon_destination_editor.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/editor/dungeon/inspectors/dungeon_room_transfer_editor.h"
#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_inspector_helpers.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "hacks/oracle/dungeon_object_label.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dungeon_layout_lints.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/object_tile_editor.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/game_primitive_card.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite_requirements.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {
namespace {

const char* GetObjectCategory(int object_id) {
  if (object_id < 0x100)
    return "Standard";
  if (object_id < 0x200)
    return "Extended";
  if (object_id >= 0xF80)
    return "Special";
  return "Unknown";
}

const char* GetObjectStreamName(int layer_value) {
  switch (layer_value) {
    case 0:
      return "Primary";
    case 1:
      return "BG2 overlay";
    case 2:
      return "BG1 overlay";
    default:
      return "Unknown";
  }
}

const char* GetSpecialLayerName(int layer_value) {
  switch (layer_value) {
    case 0:
      return "Upper layer (BG1)";
    case 1:
      return "Lower layer (BG2)";
    default:
      return "Unknown";
  }
}

void DrawObjectIndexJump(DungeonCanvasViewer& viewer) {
  auto* rooms = viewer.rooms();
  const int room_id = viewer.current_room_id();
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return;
  }
  auto& objects = (*rooms)[room_id].GetTileObjects();
  if (objects.empty()) {
    return;
  }

  auto& interaction = viewer.object_interaction();
  const auto selected = interaction.GetSelectedObjectIndices();
  int requested_object_index =
      selected.size() == 1 ? static_cast<int>(selected.front()) : 0;

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("Jump to object"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::ScaledPx(74.0f));
  bool object_index_changed = false;
  {
    gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
    object_index_changed = gui::InputScalarDeferred(
        "##WorkbenchObjectIndex", ImGuiDataType_S32, &requested_object_index,
        "%d", 0,
        {reinterpret_cast<uintptr_t>(rooms), static_cast<uint64_t>(room_id)});
    gui::AutoRegisterLastItem("input_int", "object_index",
                              "Select and locate a room object by index");
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Select object index 0-%zu"), objects.size() - 1);
  }
  if (object_index_changed) {
    const size_t target_index = static_cast<size_t>(std::clamp(
        requested_object_index, 0, static_cast<int>(objects.size()) - 1));
    interaction.SetSelectedObjects({target_index});
    viewer.ScrollToTile(objects[target_index].x(), objects[target_index].y());
  }
}

}  // namespace

void DungeonWorkbenchContent::DrawInspectorShelf(DungeonCanvasViewer& viewer,
                                                 bool /*compact*/) {
  auto& interaction = viewer.object_interaction();
  gui::IdScope shelf_scope("InspectedSelection");
  const bool placing_object = DrawObjectPlacementInspector(viewer);
  if (!placing_object && interaction.mode_manager().IsPlacementActive()) {
    ImGui::TextUnformatted(interaction.mode_manager().GetModeName());
    if (ImGui::Button("Done placing (Esc)")) {
      interaction.CancelPlacement();
    }
    {
      gui::AutoWidgetScope scope("Dungeon/Workbench");
      gui::AutoRegisterLastItem("button", "finish_placement");
    }
  } else if (!placing_object) {
    DrawInspectorShelfSelection(viewer);
  }
}

bool DungeonWorkbenchContent::DrawObjectPlacementInspector(
    DungeonCanvasViewer& viewer) {
  auto& interaction = viewer.object_interaction();
  const auto* active_preview = interaction.GetPlacementPreview();
  if (!active_preview) {
    return false;
  }
  // Setters may invalidate preview caches; draw from a stable value this frame.
  const auto object = *active_preview;
  const auto description = workbench::DescribeObjectSize(object);
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::IdScope placement_scope("PlacementInspector");
  workbench::DrawInspectorSectionHeader(ICON_MD_ADD_CIRCLE " Placing object");
  {
    gui::StyleColorGuard name_color(ImGuiCol_Text, theme.text_primary);
    ImGui::TextWrapped("%s", zelda3::ResolveDungeonObjectLabel(
                                 object.id_, viewer.current_room_id(),
                                 viewer.project(), viewer.rom())
                                 .name.c_str());
  }
  ImGui::TextDisabled("0x%03X", object.id_);

  constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_BordersInnerV |
                                     ImGuiTableFlags_RowBg |
                                     ImGuiTableFlags_NoPadOuterX;
  if (ImGui::BeginTable("Properties", 2, kFlags)) {
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(64.0f));
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    uint8_t requested_size = object.size_;
    if (workbench::DrawObjectSizeControls(object, &requested_size)) {
      interaction.SetPlacementPreviewSize(requested_size);
    }
    const bool uses_stream = zelda3::UsesRoomObjectStream(object);
    gui::LayoutHelpers::PropertyRow(uses_stream ? "Stream" : "Layer", [&]() {
      int layer = object.GetLayerValue();
      const char* stream_names[] = {"Primary", "BG2 overlay", "BG1 overlay"};
      const char* layer_names[] = {"Upper layer (BG1)", "Lower layer (BG2)"};
      ImGui::SetNextItemWidth(-1);
      if (ImGui::Combo("##Layer", &layer,
                       uses_stream ? stream_names : layer_names,
                       uses_stream ? 3 : 2)) {
        interaction.SetPlacementPreviewLayer(layer);
      }
      gui::AutoWidgetScope scope("Dungeon/Workbench");
      gui::AutoRegisterLastItem("combo", "placement_layer",
                                "Layer for the next placed object");
    });
    ImGui::EndTable();
  }

  bool repeat = interaction.GetPlacementPolicy() ==
                DungeonObjectInteraction::PlacementPolicy::kRepeat;
  if (ImGui::Checkbox(tr("Keep placing copies"), &repeat)) {
    interaction.SetPlacementPolicy(
        repeat ? DungeonObjectInteraction::PlacementPolicy::kRepeat
               : DungeonObjectInteraction::PlacementPolicy::kOnce);
  }
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("checkbox", "repeat_placement",
                              "Keep placing copies after each click");
  }
  ImGui::TextWrapped("%s", repeat
                               ? tr("Click the canvas to place each copy.")
                               : tr("Click the canvas to place, then edit."));
  if (!description.wheel_hint.empty()) {
    ImGui::TextWrapped("%s", description.wheel_hint.c_str());
  }
  if (workbench::DrawActionButton(ICON_MD_CHECK " Done placing (Esc)",
                                  ImVec2(-1, 0))) {
    interaction.CancelPlacement();
    if (interaction.GetSelectionCount() > 0) {
      FocusSelectionInspector();
    }
  }
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem(
        "button", "finish_placement",
        "Finish placement and inspect the selected object");
  }
  ImGui::Separator();
  return true;
}

void DungeonWorkbenchContent::DrawSelectedObjectActions(
    DungeonCanvasViewer& viewer, size_t index) {
  auto& interaction = viewer.object_interaction();
  auto& handler = interaction.entity_coordinator().tile_handler();
  const int room_id = viewer.current_room_id();
  const std::vector<size_t> indices = {index};
  ImGui::Spacing();
  if (edit_object_tiles_callback_) {
    const zelda3::Room* room =
        viewer.rooms() ? viewer.rooms()->GetIfLoaded(room_id) : nullptr;
    if (room != nullptr && index < room->GetTileObjects().size()) {
      const auto& selected_object = room->GetTileObjects()[index];
      const bool is_custom =
          zelda3::HasActiveCustomObjectOverride(selected_object);
      const bool can_edit_tiles =
          is_custom || zelda3::ObjectTileEditor::IsEditableStandardObject(
                           selected_object.id_);
      if (can_edit_tiles) {
        if (edit_object_tiles_error_room_id_ != room_id ||
            edit_object_tiles_error_object_id_ != selected_object.id_ ||
            edit_object_tiles_error_size_ != selected_object.size_) {
          edit_object_tiles_error_.clear();
        }
        const char* edit_label = is_custom ? ICON_MD_EDIT " Edit Tile Layout"
                                           : ICON_MD_EDIT " Edit Tiles";
        if (workbench::DrawActionButton(edit_label, ImVec2(-1, 0))) {
          const absl::Status status =
              edit_object_tiles_callback_(room_id, selected_object);
          if (status.ok()) {
            edit_object_tiles_error_.clear();
          } else {
            edit_object_tiles_error_ = std::string(status.message());
            edit_object_tiles_error_room_id_ = room_id;
            edit_object_tiles_error_object_id_ = selected_object.id_;
            edit_object_tiles_error_size_ = selected_object.size_;
          }
        }
        {
          gui::AutoWidgetScope scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("button", "edit_object_tiles", edit_label);
        }
        if (!edit_object_tiles_error_.empty()) {
          const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
          ImGui::TextColored(theme.agent.status_error, "%s",
                             edit_object_tiles_error_.c_str());
        }
      }
    }
  }
  if (workbench::DrawActionButton(ICON_MD_ADD_CIRCLE " Place another",
                                  ImVec2(-1, 0))) {
    if (interaction.BeginPlacementFromSelection()) {
      OpenObjectSelectorTool();
    }
  }
  {
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "place_another",
                              "Place another object with this size and layer");
  }
  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX;
  if (ImGui::BeginTable("##SelectedObjectActions", 2, kFlags)) {
    auto action = [](const char* label, const char* id) {
      ImGui::TableNextColumn();
      const bool clicked = workbench::DrawActionButton(label, ImVec2(-1, 0));
      gui::AutoWidgetScope scope("Dungeon/Workbench");
      gui::AutoRegisterLastItem("button", id, label);
      return clicked;
    };
    if (action(ICON_MD_CONTENT_COPY " Duplicate", "duplicate_object")) {
      (void)interaction.HandleDuplicateSelected();
    }
    if (action(ICON_MD_DELETE " Delete", "delete_object")) {
      handler.DeleteObjects(room_id, indices);
    }
    if (action(ICON_MD_FLIP_TO_FRONT " To front", "object_to_front")) {
      handler.SendToFront(room_id, indices);
    }
    if (action(ICON_MD_FLIP_TO_BACK " To back", "object_to_back")) {
      handler.SendToBack(room_id, indices);
    }
    if (action(ICON_MD_SELECT_ALL " Select same ID", "select_same_id")) {
      const bool same_layer = ImGui::GetIO().KeyShift;
      const size_t n = interaction.SelectObjectsWithSameId(index, same_layer);
      interaction.ReportBulkEdit(
          absl::StrFormat("Selected %d object%s%s", static_cast<int>(n),
                          n == 1 ? "" : "s",
                          same_layer ? " on this layer" : ""),
          false);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Select every object in this room with this "
                                 "ID. Shift-click: this layer only."));
    }
    if (action(ICON_MD_FIND_REPLACE " Replace with...", "replace_object_id")) {
      interaction.ArmReplaceSelection();
      OpenObjectSelectorTool();
    }
    ImGui::EndTable();
  }
}

void DungeonWorkbenchContent::DrawInspectorShelfSelection(
    DungeonCanvasViewer& viewer) {
  auto& interaction = viewer.object_interaction();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  const int room_id = viewer.current_room_id();
  const size_t obj_count = interaction.GetSelectionCount();
  const bool has_entity = interaction.HasEntitySelection();

  if (!has_entity && obj_count == 0) {
    if (HasMinecartRideInspectorSelection(viewer)) {
      DrawMinecartRideInspector(viewer);
      return;
    }
    ImGui::TextWrapped(
        tr("Click an object, sprite, door, or item on the canvas to inspect."));
    return;
  }

  const auto entity = interaction.GetSelectedEntity();
  const bool door = has_entity && entity.type == EntityType::Door;
  if (wall_kit_studio_panel_ && (door || (!has_entity && obj_count == 1))) {
    if (workbench::DrawActionButton(ICON_MD_GRID_ON " Edit placed pattern",
                                    ImVec2(-1, 0))) {
      const auto index =
          door ? entity.index : interaction.GetSelectedObjectIndices().front();
      wall_kit_studio_panel_->SetCanvasViewer(&viewer);
      wall_kit_studio_panel_->OpenPlacedPattern(room_id, door, index);
      OpenWallKitStudioTool();
    }
    gui::AutoWidgetScope scope("Dungeon/Workbench");
    gui::AutoRegisterLastItem("button", "edit_placed_pattern");
  }

  // ── Tile Object Selection ──
  if (obj_count > 0) {
    const auto indices = interaction.GetSelectedObjectIndices();

    // Multi-object summary + inline bulk editor (O1)
    if (indices.size() > 1 && room_id >= 0 && viewer.rooms()) {
      auto& room = (*viewer.rooms())[room_id];
      auto& objects = room.GetTileObjects();
      workbench::DrawInspectorSectionHeader(ICON_MD_SUMMARIZE
                                            " Multi-selection");
      for (size_t i = 0; i < indices.size() && i < 8; ++i) {
        size_t idx = indices[i];
        if (idx < objects.size()) {
          auto& obj = objects[idx];
          std::string name =
              zelda3::ResolveDungeonObjectLabel(obj.id_, room_id,
                                                viewer.project(), viewer.rom())
                  .name;
          ImGui::BulletText(tr("0x%03X %s"), obj.id_, name.c_str());
        }
      }
      if (indices.size() > 8) {
        ImGui::TextDisabled(tr("  ... and %zu more"), indices.size() - 8);
      }

      // Bulk editor: nudge/layer/stacking/size + destructive duplicate/delete.
      // Operations route through tile_handler / interaction, so every action
      // captures its own undo snapshot.
      auto& tile_handler = interaction.entity_coordinator().tile_handler();
      const std::vector<size_t> selection_copy(indices.begin(), indices.end());
      bool has_room_stream_object = false;
      bool has_special_layer_object = false;
      for (const size_t index : selection_copy) {
        if (index >= objects.size()) {
          continue;
        }
        if (zelda3::UsesRoomObjectStream(objects[index])) {
          has_room_stream_object = true;
        } else {
          has_special_layer_object = true;
        }
      }
      const bool has_editable_size =
          workbench::HasEditableRoomObjectSize(objects, selection_copy);

      workbench::DrawInspectorSectionHeader(ICON_MD_OPEN_WITH " Bulk Edit");

      // Nudge grid (arrow buttons around a tile-delta drag).
      ImGui::TextDisabled(
          tr("Nudge selection (%d px steps)"),
          interaction.entity_coordinator().SelectionMoveStepPixels());
      {
        gui::ItemFlagScope repeat_scope(ImGuiItemFlags_ButtonRepeat, true);
        if (gui::SmallIconButton(ICON_MD_ARROW_UPWARD "##BulkNudgeUp"))
          interaction.NudgeSelected(0, -1);
        ImGui::SameLine();
        if (gui::SmallIconButton(ICON_MD_ARROW_DOWNWARD "##BulkNudgeDown"))
          interaction.NudgeSelected(0, 1);
        ImGui::SameLine();
        if (gui::SmallIconButton(ICON_MD_ARROW_BACK "##BulkNudgeLeft"))
          interaction.NudgeSelected(-1, 0);
        ImGui::SameLine();
        if (gui::SmallIconButton(ICON_MD_ARROW_FORWARD "##BulkNudgeRight"))
          interaction.NudgeSelected(1, 0);
      }

      const float nudge_w = ImGui::GetFontSize() * 4.6f;
      ImGui::SetNextItemWidth(nudge_w);
      ImGui::DragInt("##BulkNudgeDx", &bulk_nudge_dx_, 0.25f, -63, 63, "Δx:%d");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(nudge_w);
      ImGui::DragInt("##BulkNudgeDy", &bulk_nudge_dy_, 0.25f, -63, 63, "Δy:%d");
      ImGui::SameLine();
      if (ImGui::Button(tr("Apply##BulkNudgeApply")) &&
          (bulk_nudge_dx_ != 0 || bulk_nudge_dy_ != 0)) {
        interaction.NudgeSelected(bulk_nudge_dx_, bulk_nudge_dy_);
        bulk_nudge_dx_ = 0;
        bulk_nudge_dy_ = 0;
      }

      ImGui::Spacing();
      if (has_room_stream_object && !has_special_layer_object) {
        ImGui::TextDisabled(tr("Object stream (set all)"));
        if (ImGui::SmallButton(tr("Primary##BulkPlacement0")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 0);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("BG2 overlay##BulkPlacement1")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 1);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("BG1 overlay##BulkPlacement2")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 2);
      } else if (has_special_layer_object && !has_room_stream_object) {
        ImGui::TextDisabled(tr("Special layer (set all)"));
        if (ImGui::SmallButton(tr("Upper (BG1)##BulkPlacement0")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 0);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Lower (BG2)##BulkPlacement1")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 1);
      } else {
        ImGui::TextDisabled(tr("Stored placement (mixed selection)"));
        if (ImGui::SmallButton(tr("Primary / Upper (BG1)##BulkPlacement0")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 0);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("BG2 overlay / Lower (BG2)##BulkPlacement1")))
          tile_handler.UpdateObjectsLayer(room_id, selection_copy, 1);
      }

      ImGui::Spacing();
      ImGui::TextDisabled(tr("Object ID (set all)"));
      if (ImGui::SmallButton(ICON_MD_FIND_REPLACE " Replace with...##BulkId")) {
        interaction.ArmReplaceSelection();
        OpenObjectSelectorTool();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s", tr("Pick an object in the selector; every selected object "
                     "takes its ID in one undo step. Torches and blocks are "
                     "skipped."));
      }
      if (const auto* brush = interaction.GetPlacementPreview()) {
        ImGui::SameLine();
        const int16_t brush_id = brush->id_;
        if (ImGui::SmallButton(absl::StrFormat(ICON_MD_BRUSH
                                               " Brush $%03X##BulkIdBrush",
                                               brush_id)
                                   .c_str())) {
          (void)interaction.ReplaceSelectedObjectsId(brush_id);
          interaction.CancelPlacement();
        }
      }

      ImGui::Spacing();
      ImGui::TextDisabled(tr("Stacking"));
      if (ImGui::SmallButton(ICON_MD_FLIP_TO_FRONT " Front##BulkFront"))
        tile_handler.SendToFront(room_id, selection_copy);
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_MD_FLIP_TO_BACK " Back##BulkBack"))
        tile_handler.SendToBack(room_id, selection_copy);
      ImGui::SameLine();
      if (gui::SmallIconButton(ICON_MD_KEYBOARD_ARROW_UP "##BulkFwd"))
        tile_handler.MoveForward(room_id, selection_copy);
      ImGui::SameLine();
      if (gui::SmallIconButton(ICON_MD_KEYBOARD_ARROW_DOWN "##BulkBwd"))
        tile_handler.MoveBackward(room_id, selection_copy);

      ImGui::Spacing();
      ImGui::TextDisabled(tr("Size"));
      {
        gui::DisabledScope disabled_size(!has_editable_size);
        if (gui::SmallIconButton(ICON_MD_REMOVE "##BulkSizeDec"))
          tile_handler.ResizeObjects(room_id, selection_copy, -1);
        ImGui::SameLine();
        if (gui::SmallIconButton(ICON_MD_ADD "##BulkSizeInc"))
          tile_handler.ResizeObjects(room_id, selection_copy, 1);
      }

      ImGui::Spacing();
      if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Duplicate##BulkDup"))
        (void)interaction.HandleDuplicateSelected();
      ImGui::SameLine();
      {
        gui::StyleColorGuard danger_colors({
            {ImGuiCol_Button, theme.agent.status_error},
            {ImGuiCol_ButtonHovered, theme.agent.status_error.Lighter(0.08f)},
        });
        if (ImGui::SmallButton(ICON_MD_DELETE " Delete##BulkDel"))
          ImGui::OpenPopup("##BulkDeleteConfirm");
      }

      if (ImGui::BeginPopup("##BulkDeleteConfirm")) {
        ImGui::TextColored(
            theme.agent.status_error, ICON_MD_WARNING " Delete %zu object%s?",
            selection_copy.size(), selection_copy.size() == 1 ? "" : "s");
        ImGui::Separator();
        if (ImGui::Button(tr("Cancel##BulkDelCancel"))) {
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        {
          gui::StyleColorGuard confirm_colors({
              {ImGuiCol_Button, theme.agent.status_error},
          });
          if (ImGui::Button(ICON_MD_DELETE " Confirm##BulkDelConfirm")) {
            tile_handler.DeleteObjects(room_id, selection_copy);
            ImGui::CloseCurrentPopup();
          }
        }
        ImGui::EndPopup();
      }
    }

    // Single-object detailed inspector
    if (indices.size() == 1 && room_id >= 0 && viewer.rooms()) {
      auto& room = (*viewer.rooms())[room_id];
      auto& objects = room.GetTileObjects();
      const size_t idx = indices.front();
      if (idx < objects.size()) {
        // Stream changes can reorder and replace the room's object vector.
        // Keep this frame's property values independent of that storage.
        const auto obj = objects[idx];
        const auto object_label = zelda3::ResolveDungeonObjectLabel(
            obj.id_, room_id, viewer.project(), viewer.rom());
        const bool uses_room_stream = zelda3::UsesRoomObjectStream(obj);
        int displayed_layer = obj.GetLayerValue();
        const auto chest_index = zelda3::ChestIndexForObject(objects, idx);
        const bool editable =
            viewer.IsObjectInteractionEnabled() && !viewer.header_read_only();

        const bool pushable = (obj.options() & zelda3::ObjectOption::Block) !=
                              zelda3::ObjectOption::Nothing;
        if (pushable) {
          ImGui::TextUnformatted("Pushable block");
          const auto& block_theme = gui::ThemeManager::Get().GetCurrentTheme();
          if (viewer.rom()) {
            const auto table = zelda3::GetBlockTableUsage(*viewer.rom());
            if (table.ok()) {
              const bool full = table->saved >= table->capacity;
              const float frac =
                  table->capacity > 0
                      ? std::clamp(static_cast<float>(table->saved) /
                                       static_cast<float>(table->capacity),
                                   0.0f, 1.0f)
                      : 0.0f;
              const std::string cap_label =
                  absl::StrFormat("%d / %d%s", table->saved, table->capacity,
                                  full ? " (Full)" : "");
              if (full) {
                gui::StyleColorGuard bar_guard(
                    ImGuiCol_PlotHistogram,
                    gui::ConvertColorToImVec4(block_theme.warning));
                ImGui::ProgressBar(frac, ImVec2(-1, 0), cap_label.c_str());
              } else {
                ImGui::ProgressBar(frac, ImVec2(-1, 0), cap_label.c_str());
              }
              if (obj.block_load_order() >= 0) {
                ImGui::TextDisabled("Table slot #%d (fixed)",
                                    obj.block_load_order());
              } else if (full) {
                gui::StyleColorGuard warn_guard(
                    ImGuiCol_Text,
                    gui::ConvertColorToImVec4(block_theme.warning));
                ImGui::TextWrapped(
                    "Unsaved new block — table is full (torch data follows). "
                    "Move an existing slot instead.");
              } else {
                ImGui::TextDisabled("New block (uses 1 slot on save)");
              }
            } else {
              ImGui::TextWrapped("Block table unavailable");
            }
          }
          const char* draw_label = displayed_layer == 0   ? "Upper (BG1)"
                                   : displayed_layer == 1 ? "Lower (BG2)"
                                                          : "Invalid";
          const char* beh_label =
              (obj.block_behavior_layer() & 0x01) != 0 ? "Lower" : "Upper";
          ImGui::TextDisabled("Draw: %s  |  Pit/behavior: %s", draw_label,
                              beh_label);
          if (displayed_layer != obj.block_behavior_layer()) {
            ImGui::TextColored(
                gui::ConvertColorToImVec4(block_theme.warning),
                "Draw and pit layers differ. Moving keeps both.");
          }
        } else {
          ImGui::TextWrapped("%s  ($%03X)", object_label.name.c_str(), obj.id_);
        }
        DrawSelectedObjectPrimitiveBadge(viewer, room, room_id, idx, obj.id_);
        if (ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();
          if (object_label.interaction) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24);
            ImGui::TextUnformatted(object_label.interaction);
            ImGui::PopTextWrapPos();
          }
          ImGui::Text("Object %zu, %s (Type %d)", idx,
                      GetObjectCategory(obj.id_),
                      zelda3::GetObjectSubtype(obj.id_));
          ImGui::Text("Pixel (%d, %d), %s", obj.x_ * 8, obj.y_ * 8,
                      uses_room_stream ? GetObjectStreamName(displayed_layer)
                                       : GetSpecialLayerName(displayed_layer));
          const auto description = workbench::DescribeObjectSize(obj);
          if (!description.wheel_hint.empty())
            ImGui::TextUnformatted(description.wheel_hint.c_str());
          ImGui::EndTooltip();
        }

        const bool warp_tile = zelda3::IsWarpTileObjectId(obj.id_);
        if ((warp_tile || zelda3::IsPitObjectId(obj.id_)) &&
            !zelda3::HasActiveCustomObjectOverride(obj)) {
          if (ImGui::CollapsingHeader(
                  warp_tile ? "Warp destinations" : "Pit destinations",
                  ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawDungeonDestinationEditor(
                viewer, warp_tile ? DestinationView::kSelectedWarpTile
                                  : DestinationView::kSelectedPit);
            if (viewer.current_room_id() != room_id)
              return;
          }
        }

        if (chest_index) {
          const bool has_contents =
              room.AreChestsLoaded() && *chest_index < room.GetChests().size();
          if (has_contents) {
            const auto chest = room.GetChests()[*chest_index];
            ImGui::TextWrapped(
                "Contents: %s",
                GetDungeonChestItemLabel(chest.id, viewer.project()).c_str());
            ImGui::Text("Size: %s", chest.size ? "Big" : "Small");
          } else {
            ImGui::TextDisabled("Contents unavailable");
            ImGui::Text("Size: %s", obj.id_ == 0xFB1 ? "Big" : "Small");
          }
          {
            gui::DisabledScope disabled_edit_chest(!editable || !has_contents);
            if (ImGui::Button("Edit Chest...", ImVec2(-1, 0))) {
              const auto status = viewer.OpenChestEditor(room_id, *chest_index);
              viewer.chest_editor_state().error =
                  status.ok() ? "" : std::string(status.message());
            }
            {
              gui::AutoWidgetScope scope("Dungeon/Workbench");
              gui::AutoRegisterLastItem("button", "edit_chest");
            }
          }
          if (!viewer.chest_editor_state().error.empty())
            ImGui::TextWrapped("%s", viewer.chest_editor_state().error.c_str());
        }

        const bool show_properties =
            !chest_index ||
            ImGui::CollapsingHeader("Properties##ChestProperties");
        if (chest_index) {
          gui::AutoWidgetScope scope("Dungeon/Workbench");
          gui::AutoRegisterLastItem("collapsing_header", "chest_properties");
        }
        if (show_properties) {
          {
            gui::DisabledScope disabled_props(!editable);
            // Property edits retain the existing handlers and validation.
            constexpr ImGuiTableFlags kPropsFlags =
                ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_NoPadOuterX;
            if (ImGui::BeginTable("##SelObjProps", 2, kPropsFlags)) {
              ImGui::TableSetupColumn("Prop", ImGuiTableColumnFlags_WidthFixed,
                                      gui::ScaledPx(56.0f));
              ImGui::TableSetupColumn("Val",
                                      ImGuiTableColumnFlags_WidthStretch);

              // ID
              gui::LayoutHelpers::PropertyRow("ID", [&]() {
                uint16_t obj_id = static_cast<uint16_t>(obj.id_ & 0x0FFF);
                if (auto res = gui::InputHexWordEx("##SelObjId", &obj_id,
                                                   gui::ScaledPx(80.0f), true);
                    res.ShouldApply()) {
                  obj_id &= 0x0FFF;
                  interaction.SetObjectId(idx, static_cast<int16_t>(obj_id));
                }
              });

              // Position
              gui::LayoutHelpers::PropertyRow("Pos", [&]() {
                int pos_x = obj.x_;
                int pos_y = obj.y_;
                ImGui::SetNextItemWidth(gui::ScaledPx(60.0f));
                bool x_changed =
                    ImGui::DragInt("##SelObjX", &pos_x, 0.1f, 0, 63, "X:%d");
                {
                  gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
                  gui::AutoRegisterLastItem(
                      "drag_int", "selected_object_x",
                      "Selected room object X coordinate");
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(gui::ScaledPx(60.0f));
                bool y_changed =
                    ImGui::DragInt("##SelObjY", &pos_y, 0.1f, 0, 63, "Y:%d");
                {
                  gui::AutoWidgetScope automation_scope("Dungeon/Workbench");
                  gui::AutoRegisterLastItem(
                      "drag_int", "selected_object_y",
                      "Selected room object Y coordinate");
                }
                if (x_changed || y_changed) {
                  int delta_x = pos_x - obj.x_;
                  int delta_y = pos_y - obj.y_;
                  interaction.entity_coordinator().tile_handler().MoveObjects(
                      room_id, {idx}, delta_x, delta_y);
                }
              });

              uint8_t requested_size = obj.size_;
              if (workbench::DrawObjectSizeControls(obj, &requested_size)) {
                interaction.SetObjectSize(idx, requested_size);
              }

              gui::LayoutHelpers::PropertyRow(
                  uses_room_stream ? "Stream"
                  : pushable       ? "Draw"
                                   : "Layer",
                  [&]() {
                    int layer = displayed_layer;
                    const char* stream_names[] = {"Primary", "BG2 overlay",
                                                  "BG1 overlay"};
                    const char* special_layer_names[] = {"Upper layer (BG1)",
                                                         "Lower layer (BG2)"};
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##SelObjLayer", &layer,
                                     uses_room_stream ? stream_names
                                                      : special_layer_names,
                                     uses_room_stream
                                         ? IM_ARRAYSIZE(stream_names)
                                         : IM_ARRAYSIZE(special_layer_names))) {
                      const int max_layer = uses_room_stream ? 2 : 1;
                      layer = std::clamp(layer, 0, max_layer);
                      if (interaction.SetObjectLayer(
                              idx, static_cast<zelda3::RoomObject::LayerType>(
                                       layer))) {
                        displayed_layer = layer;
                      }
                    }
                  });
              if (pushable) {
                gui::LayoutHelpers::PropertyRow("Pit / collision", [&]() {
                  int behavior = obj.block_behavior_layer();
                  const char* layers[] = {"Upper (BG1)", "Lower (BG2)"};
                  ImGui::SetNextItemWidth(-1);
                  if (ImGui::Combo("##BlockBehavior", &behavior, layers, 2))
                    interaction.entity_coordinator()
                        .tile_handler()
                        .SetBlockBehaviorLayer(room_id, idx, behavior);
                  if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(
                        "Layer checked when pushed over a pit. "
                        "Changing this leaves the artwork in place.");
                });
              }
              ImGui::EndTable();
            }
            // Actions can reallocate the room's object vector; no object references
            // are used after this point.
            const auto current_indices = interaction.GetSelectedObjectIndices();
            if (current_indices.size() == 1) {
              DrawSelectedObjectActions(viewer, current_indices.front());
              if (HasMinecartRideInspectorSelection(viewer)) {
                ImGui::Separator();
                DrawMinecartRideInspector(viewer);
              }
            }
          }
          if (ImGui::CollapsingHeader("Details##SelectionDetails")) {
            if (ImGui::TreeNodeEx(tr("Debug / Index Jump"),
                                  ImGuiTreeNodeFlags_SpanAvailWidth)) {
              DrawObjectIndexJump(viewer);
              ImGui::TreePop();
            }
          }
        }
      }
    }
  }

  if (has_entity) {
    workbench::DrawInspectorSectionHeader(ICON_MD_SELECT_ALL
                                          " Entity Selection");
    DrawDungeonEntityInspector(viewer);
  }
}

void DungeonWorkbenchContent::DrawRoomContextHeader(
    DungeonCanvasViewer& viewer) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  int room_id = viewer.current_room_id();
  if (room_id < 0 && current_room_id_) {
    room_id = *current_room_id_;
  }

  const std::string room_label =
      (room_id >= 0)
          ? dungeon_project_labels::GetRoomLabel(viewer.project(), room_id)
          : std::string("None");

  bool room_dirty = false;
  if (auto* rooms = viewer.rooms(); rooms && room_id >= 0) {
    if (const auto* room = rooms->GetIfMaterialized(room_id)) {
      room_dirty = room->HasUnsavedChanges();
    }
  }

  // Room header: concise dungeon/blockset context + copy/rename actions without
  // duplicating the active room tab's [ID] Name label directly above.
  if (room_id >= 0) {
    if (!viewer.project() && !room_dungeon_cache_built_ && rom_ &&
        rom_->is_loaded()) {
      BuildRoomDungeonCache();
    }
    std::string project_group_name =
        dungeon_project_labels::GetDungeonNameForRoom(viewer.project(),
                                                      room_id);
    const char* group_name =
        project_group_name.empty() ? nullptr : project_group_name.c_str();
    if (!group_name && !viewer.project()) {
      auto cache_it = room_dungeon_cache_.find(room_id);
      if (cache_it != room_dungeon_cache_.end() && !cache_it->second.empty()) {
        group_name = cache_it->second.c_str();
      }
    }
    if (!group_name && !viewer.project()) {
      auto* rooms = viewer.rooms();
      if (rooms && room_id < static_cast<int>(rooms->size())) {
        group_name = DungeonRoomSelector::GetBlocksetGroupName(
            (*rooms)[room_id].blockset());
      }
    }

    ImGui::AlignTextToFramePadding();
    if (group_name != nullptr && *group_name != '\0') {
      ImGui::Text(ICON_MD_CASTLE " %s", group_name);
    } else {
      ImGui::Text(ICON_MD_CASTLE " 0x%03X", room_id);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("[%03X] %s", room_id, room_label.c_str());
    }
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##CopyRoomId")) {
      char buf[16];
      snprintf(buf, sizeof(buf), "0x%03X", room_id);
      ImGui::SetClipboardText(buf);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Copy room ID (0x%03X) to clipboard"), room_id);
    }

    if (room_label_edit_callback_ && viewer.project() != nullptr) {
      ImGui::SameLine();
      if (gui::SmallIconButton(ICON_MD_EDIT "##RenameRoom")) {
        snprintf(room_rename_buffer_, sizeof(room_rename_buffer_), "%s",
                 room_label.c_str());
        room_rename_error_.clear();
        ImGui::OpenPopup("RenameRoomModal");
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Rename Room 0x%03X for this project"), room_id);
      }
      gui::AutoRegisterLastItem("button", "rename_room_button");
    }

    if (ImGui::BeginPopup("RenameRoomModal")) {
      const auto apply = [&](std::optional<std::string> label) {
        const absl::Status status =
            room_label_edit_callback_
                ? room_label_edit_callback_(room_id, std::move(label))
                : absl::FailedPreconditionError("Room names are read-only");
        if (status.ok()) {
          ImGui::CloseCurrentPopup();
        } else {
          room_rename_error_ = std::string(status.message());
        }
      };

      ImGui::Text(ICON_MD_EDIT " Rename Room 0x%03X", room_id);
      ImGui::Separator();
      ImGui::Spacing();

      ImGui::TextDisabled(tr("Project Room Name:"));
      ImGui::SetNextItemWidth(gui::ScaledPx(260.0f));
      const bool enter_pressed = ImGui::InputText(
          "##RoomNameInput", room_rename_buffer_, sizeof(room_rename_buffer_),
          ImGuiInputTextFlags_EnterReturnsTrue);
      gui::AutoRegisterLastItem("input_text", "rename_room_input");

      ImGui::Spacing();
      const bool has_name = room_rename_buffer_[0] != '\0';
      bool save_clicked = false;
      {
        gui::DisabledScope disabled_save(!has_name);
        save_clicked = ImGui::Button(ICON_MD_SAVE " Save");
      }
      gui::AutoRegisterLastItem("button", "rename_room_save");
      if (has_name && (save_clicked || enter_pressed)) {
        apply(std::string(room_rename_buffer_));
      }

      ImGui::SameLine();
      if (dungeon_project_labels::HasCustomRoomLabel(viewer.project(),
                                                     room_id)) {
        if (ImGui::Button(ICON_MD_RESTORE " Reset")) {
          apply(std::nullopt);
        }
        gui::AutoRegisterLastItem("button", "rename_room_reset");
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(tr("Reset to default/registry name"));
        }
        ImGui::SameLine();
      }

      if (ImGui::Button(ICON_MD_CANCEL " Cancel")) {
        ImGui::CloseCurrentPopup();
      }
      gui::AutoRegisterLastItem("button", "rename_room_cancel");

      if (!room_rename_error_.empty()) {
        ImGui::TextColored(theme.agent.status_error, "%s",
                           room_rename_error_.c_str());
      }

      ImGui::EndPopup();
    }

    const bool is_custom_name =
        dungeon_project_labels::HasCustomRoomLabel(viewer.project(), room_id);
    if (is_custom_name) {
      ImGui::SameLine();
      ImGui::TextColored(theme.primary, "(custom)");
    }

    if (room_dirty) {
      ImGui::SameLine();
      ImGui::TextColored(theme.agent.status_warning, "Unsaved");
    }
  } else {
    ImGui::TextUnformatted(tr("Room: None"));
  }
}

void DungeonWorkbenchContent::DrawRoomLayoutLintSection(
    DungeonCanvasViewer& viewer, const zelda3::Room& room, int room_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto& findings = viewer.GetRoomLayoutLints(room, room_id);

  // Also surface missing sprite graphics ([SPR-GFX-001]) in this room so a
  // room with unloaded custom sprite sheets (e.g. Darknut 0x1D) never shows
  // as clean and jumps straight to the sprite's remediation controls.
  struct MissingSpriteFinding {
    size_t sprite_index = 0;
    uint8_t sprite_id = 0;
    std::string label;
    std::string detail;
  };
  std::vector<MissingSpriteFinding> sprite_findings;
  auto& sprite_handler =
      viewer.object_interaction().entity_coordinator().sprite_handler();
  const auto& sprites = room.GetSprites();
  for (size_t i = 0; i < sprites.size(); ++i) {
    const auto& s = sprites[i];
    if (s.deleted() || s.IsOverlord()) {
      continue;
    }
    const auto eval = sprite_handler.EvaluateRoomSpriteLoad(s.id(), false);
    if (eval.has_value() &&
        eval->status == zelda3::SpriteLoadStatus::kMissingSheet) {
      std::string sname = eval->resolved_name.empty()
                              ? absl::StrFormat("Sprite $%02X", s.id())
                              : eval->resolved_name;
      std::string detail;
      if (eval->expected_primary.has_value() &&
          !eval->expected_primary->allowed_sheets.empty()) {
        detail =
            absl::StrFormat("slot %u needs $%02X (spriteset $%02X has $%02X)",
                            eval->expected_primary->slot,
                            eval->expected_primary->allowed_sheets.front(),
                            room.spriteset(), eval->actual_primary_sheet);
      } else {
        detail = absl::StrFormat("sheet missing in spriteset $%02X",
                                 room.spriteset());
      }
      sprite_findings.push_back(
          {i, s.id(),
           absl::StrFormat("[SPR-GFX-001] %s ($%02X) — %s", sname.c_str(),
                           s.id(), detail.c_str()),
           detail});
    }
  }

  const size_t total_issues = findings.size() + sprite_findings.size();
  const std::string header =
      total_issues == 0
          ? std::string(ICON_MD_CHECK_CIRCLE
                        " Room Lints (0 · clean)###RoomLayoutLints")
          : absl::StrFormat(ICON_MD_WARNING
                            " Room Lints (%zu)###RoomLayoutLints",
                            total_issues);
  if (!workbench::BeginInspectorSection(header.c_str(), total_issues > 0)) {
    return;
  }
  ImGui::Checkbox(tr("Show Canvas Boxes##LintOverlayToggle"),
                  viewer.mutable_show_layout_lint_overlay());
  if (total_issues == 0) {
    ImGui::TextColored(theme.agent.status_success, "%s",
                       tr("All 11 structural checks and sprite sheets pass."));
    return;
  }
  for (size_t i = 0; i < sprite_findings.size(); ++i) {
    const auto& sf = sprite_findings[i];
    gui::IdScope spr_lint_id(static_cast<int>(1000 + i));
    gui::StyleColorGuard warn_col(ImGuiCol_Text, theme.agent.status_warning);
    if (ImGui::Selectable(sf.label.c_str(), false)) {
      viewer.object_interaction().SelectEntity(EntityType::Sprite,
                                               sf.sprite_index);
      if (sf.sprite_index < sprites.size()) {
        viewer.ScrollToTile(sprites[sf.sprite_index].x() * 2,
                            sprites[sf.sprite_index].y() * 2);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Click to select sprite and view compatible spritesets / fix path.");
    }
  }
  for (size_t i = 0; i < findings.size(); ++i) {
    const auto& f = findings[i];
    gui::IdScope lint_id(static_cast<int>(i));
    const bool focused = viewer.focused_layout_lint_index().has_value() &&
                         *viewer.focused_layout_lint_index() == i;
    const std::string row_label =
        absl::StrFormat("!%zu [%s] (%d,%d)", i + 1, f.id, f.tile_x, f.tile_y);
    if (ImGui::Selectable(row_label.c_str(), focused)) {
      viewer.set_focused_layout_lint_index(i);
      if (f.object_index.has_value() &&
          *f.object_index < room.GetTileObjects().size()) {
        viewer.object_interaction().SetSelectedObjects({*f.object_index});
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
      ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
      ImGui::TextUnformatted(f.message.c_str());
      if (!f.suggested_action.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Fix: %s", f.suggested_action.c_str());
      }
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
  }
}

void DungeonWorkbenchContent::DrawSelectedObjectPrimitiveBadge(
    DungeonCanvasViewer& viewer, const zelda3::Room& room, int room_id,
    size_t obj_index, int16_t obj_id) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (cached_prim_room_id_ != room_id || cached_prim_obj_id_ != obj_id) {
    cached_prim_room_id_ = room_id;
    cached_prim_obj_id_ = obj_id;
    cached_prim_card_.reset();
    if (viewer.rom() && viewer.rom()->is_loaded()) {
      zelda3::GamePrimitiveCardOptions opts;
      opts.kind = "object";
      opts.id = static_cast<uint32_t>(obj_id & 0xFFF);
      opts.room_id = room_id;
      opts.rom = viewer.rom();
      if (auto card = zelda3::BuildGamePrimitiveCard(opts); card.ok()) {
        cached_prim_card_ = std::move(*card);
      }
    }
  }

  // Surface any active layout lint directly targeting this object.
  const auto& lints = viewer.GetRoomLayoutLints(room, room_id);
  for (size_t i = 0; i < lints.size(); ++i) {
    if (lints[i].object_index.has_value() &&
        *lints[i].object_index == obj_index) {
      ImGui::TextColored(theme.agent.status_warning,
                         ICON_MD_WARNING " Lint !%zu: %s", i + 1,
                         lints[i].id.c_str());
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", lints[i].message.c_str());
      }
      break;
    }
  }

  if (cached_prim_card_.has_value()) {
    const auto& card = *cached_prim_card_;
    if (!card.hard_stops.empty()) {
      ImGui::TextColored(theme.agent.status_warning,
                         ICON_MD_SHIELD " Guard: %zu hard stop(s)",
                         card.hard_stops.size());
      if (ImGui::IsItemHovered()) {
        std::string tip = "GamePrimitive hard_stops:\n";
        for (const auto& s : card.hard_stops) {
          tip += " - " + s + "\n";
        }
        ImGui::SetTooltip("%s", tip.c_str());
      }
    } else if (card.interaction.liftable && !card.interaction.role.empty()) {
      ImGui::TextDisabled(ICON_MD_PAN_TOOL " Liftable: %s",
                          card.interaction.role.c_str());
    }
  }
}

void DungeonWorkbenchContent::DrawRoomContextRow(DungeonCanvasViewer& viewer) {
  auto* rooms = viewer.rooms();
  const int room_id = viewer.current_room_id();
  if (!rooms || room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return;
  }
  const bool wide =
      ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 55.0f;
  {
    gui::IdScope ctx_scope("WorkbenchRoomContext");
    if (ImGui::BeginTable("##RoomContextRow", wide ? 2 : 1,
                          ImGuiTableFlags_BordersOuterH |
                              ImGuiTableFlags_NoPadOuterX |
                              ImGuiTableFlags_SizingStretchProp)) {
      if (wide) {
        ImGui::TableSetupColumn("Room", ImGuiTableColumnFlags_WidthFixed,
                                ImGui::GetFontSize() * 19.0f);
        ImGui::TableSetupColumn("Properties",
                                ImGuiTableColumnFlags_WidthStretch);
      }
      ImGui::TableNextColumn();
      DrawRoomContextHeader(viewer);
      ImGui::TableNextColumn();
      DrawDungeonRoomPropertyFields(
          viewer, (*rooms)[room_id], room_id,
          RoomPropertyLayout::kCoreGraphicsRow,
          [&]() { DrawPitDamageControls(room_id, true); });
      ImGui::EndTable();
    }
  }
}

void DungeonWorkbenchContent::DrawInspectorShelfRoom(
    DungeonCanvasViewer& viewer) {
  int room_id = viewer.current_room_id();
  if (room_id < 0 && current_room_id_) {
    room_id = *current_room_id_;
  }
  if (!layout_state_.show_room_context_row) {
    DrawRoomContextHeader(viewer);
  }

  // Room properties share the editor's validated metadata edit boundary.
  if (auto* rooms = viewer.rooms();
      rooms && room_id >= 0 && room_id < static_cast<int>(rooms->size())) {
    auto& room = (*rooms)[room_id];

    if (!layout_state_.show_room_context_row) {
      ImGui::Spacing();
      DrawDungeonRoomPropertyFields(
          viewer, room, room_id, RoomPropertyLayout::kCoreGraphicsRow,
          [&]() { DrawPitDamageControls(room_id, true); });
    }

    ImGui::Spacing();
    DrawRoomLayoutLintSection(viewer, room, room_id);

    ImGui::Spacing();
    workbench::DrawInspectorSectionHeader("Room behavior");
    DrawDungeonRoomPropertyFields(viewer, room, room_id,
                                  RoomPropertyLayout::kRoomDetails);
    ImGui::Spacing();
    workbench::DrawInspectorSectionHeader("Warps & stairs");
    DrawDungeonDestinationEditor(viewer);
    if (viewer.current_room_id() != room_id)
      return;
  } else {
    ImGui::TextDisabled(tr("Room properties unavailable"));
  }

  if (workbench::BeginInspectorSection(
          ICON_MD_CONTENT_COPY " Clone / Import Room", false)) {
    if (viewer.room_transfer_state().popup_open) {
      ImGui::TextWrapped("Room transfer is open in the canvas dialog.");
    } else {
      DrawDungeonRoomTransferEditor(viewer);
    }
  }
}

void DungeonWorkbenchContent::DrawRoomPropertiesViewBody(
    DungeonCanvasViewer* viewer) {
  if (!viewer) {
    ImGui::TextDisabled(tr("No active room"));
    return;
  }
  if (is_standalone_tool_open_ &&
      is_standalone_tool_open_("dungeon.room_properties")) {
    if (ImGui::Button(tr("Focus Room Properties Window")) &&
        open_and_focus_standalone_tool_) {
      open_and_focus_standalone_tool_("dungeon.room_properties");
    }
    return;
  }

  const ImVec4 active_col = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
  const ImVec4 idle_col = ImGui::GetStyleColorVec4(ImGuiCol_Button);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled(tr("Order:"));
  ImGui::SameLine();
  {
    gui::StyleColorGuard guard(
        ImGuiCol_Button, use_zscream_room_props_order_ ? active_col : idle_col);
    if (ImGui::SmallButton(tr("ZScream##RoomPropsOrder"))) {
      use_zscream_room_props_order_ = true;
    }
  }
  ImGui::SameLine();
  {
    gui::StyleColorGuard guard(ImGuiCol_Button, !use_zscream_room_props_order_
                                                    ? active_col
                                                    : idle_col);
    if (ImGui::SmallButton(tr("Current##RoomPropsOrder"))) {
      use_zscream_room_props_order_ = false;
    }
  }
  if (open_and_focus_standalone_tool_) {
    const float popout_w = ImGui::GetFrameHeight();
    const float right_x =
        ImGui::GetCursorPosX() +
        std::max(0.0f, ImGui::GetContentRegionAvail().x - popout_w);
    ImGui::SameLine(right_x);
    if (gui::SmallIconButton(ICON_MD_OPEN_IN_NEW "##PopOutRoomProps",
                             popout_w)) {
      open_and_focus_standalone_tool_("dungeon.room_properties");
    }
    gui::AutoWidgetScope scope("Dungeon/Workbench/RoomProps");
    gui::AutoRegisterLastItem("button", "pop_out_room_props",
                              "Pop out Room Properties");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Pop out Room Properties into standalone window"));
    }
    if (!layout_state_.show_room_context_row)
      ImGui::SameLine();
  }

  if (!use_zscream_room_props_order_) {
    DrawInspectorShelfRoom(*viewer);
    return;
  }

  int room_id = viewer->current_room_id();
  if (room_id < 0 && current_room_id_) {
    room_id = *current_room_id_;
  }
  if (!layout_state_.show_room_context_row) {
    DrawRoomContextHeader(*viewer);
  }

  if (auto* rooms = viewer->rooms();
      rooms && room_id >= 0 && room_id < static_cast<int>(rooms->size())) {
    auto& room = (*rooms)[room_id];
    ImGui::Spacing();
    DrawDungeonRoomPropertyFields(
        *viewer, room, room_id, RoomPropertyLayout::kFull,
        [this, room_id]() { DrawPitDamageControls(room_id, true); });
    ImGui::Spacing();
    workbench::DrawInspectorSectionHeader(tr("Warps & stairs"));
    DrawDungeonDestinationEditor(*viewer);
    if (viewer->current_room_id() != room_id) {
      return;
    }
  } else {
    ImGui::TextDisabled(tr("Room properties unavailable"));
  }

  if (workbench::BeginInspectorSection(
          ICON_MD_CONTENT_COPY " Clone / Import Room", false)) {
    if (viewer->room_transfer_state().popup_open) {
      ImGui::TextWrapped(tr("Room transfer is open in the canvas dialog."));
    } else {
      DrawDungeonRoomTransferEditor(*viewer);
    }
  }
}

}  // namespace yaze::editor
