#include "zelda3/dungeon/dungeon_object_editor.h"

#include <algorithm>
#include <string>

#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/object_stream_ordering.h"

namespace yaze {
namespace zelda3 {

void DungeonObjectEditor::DrawPropertyUI() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  if (!config_.show_property_panel ||
      selection_state_.selected_objects.empty()) {
    return;
  }

  if (selection_state_.selected_objects.size() == 1) {
    size_t obj_idx = selection_state_.selected_objects[0];
    if (obj_idx < current_room_->GetTileObjectCount()) {
      auto& obj = current_room_->GetTileObject(obj_idx);

      // ========== Identity Section ==========
      gui::SectionHeader(ICON_MD_TAG, "Identity", theme.primary);
      if (gui::BeginPropertyTable("##IdentityProps")) {
        // Object index
        gui::PropertyRow("Object #", static_cast<int>(obj_idx));

        // Object ID with name
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("ID");
        ImGui::TableNextColumn();
        std::string obj_name = GetObjectName(obj.id_);
        ImGui::Text("0x%03X", obj.id_);
        ImGui::SameLine();
        ImGui::TextColored(theme.text_secondary, "(%s)", obj_name.c_str());

        // Object type/subtype
        int subtype = GetObjectSubtype(obj.id_);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("Type");
        ImGui::TableNextColumn();
        ImGui::Text("Subtype %d", subtype);

        gui::EndPropertyTable();
      }

      ImGui::Spacing();

      // ========== Position Section ==========
      gui::SectionHeader(ICON_MD_PLACE, "Position", theme.primary);
      if (gui::BeginPropertyTable("##PositionProps")) {
        // X Position
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("X");
        ImGui::TableNextColumn();
        int x = obj.x();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputInt("##X", &x, 1, 4)) {
          if (x >= 0 && x < 64 && obj.x() != x) {
            current_room_->MarkSaveDirtyForTileObject(obj);
            obj.set_x(x);
            current_room_->MarkSaveDirtyForTileObject(obj);
            if (object_changed_callback_) {
              object_changed_callback_(obj_idx, obj);
            }
          }
        }

        // Y Position
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("Y");
        ImGui::TableNextColumn();
        int y = obj.y();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputInt("##Y", &y, 1, 4)) {
          if (y >= 0 && y < 64 && obj.y() != y) {
            current_room_->MarkSaveDirtyForTileObject(obj);
            obj.set_y(y);
            current_room_->MarkSaveDirtyForTileObject(obj);
            if (object_changed_callback_) {
              object_changed_callback_(obj_idx, obj);
            }
          }
        }

        gui::EndPropertyTable();
      }

      ImGui::Spacing();

      // ========== Appearance Section ==========
      gui::SectionHeader(ICON_MD_PALETTE, "Appearance", theme.primary);
      if (gui::BeginPropertyTable("##AppearanceProps")) {
        // Size (for Type 1 objects only)
        if (IsRoomObjectSizeEditable(obj.id_)) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("Size");
          ImGui::TableNextColumn();
          int size = obj.size();
          ImGui::SetNextItemWidth(-1);
          if (ImGui::SliderInt("##Size", &size, 0, 15, "0x%02X")) {
            (void)ResizeObject(obj_idx, size);
          }
        }

        // Object ID (editable)
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("Change ID");
        ImGui::TableNextColumn();
        int id = obj.id_;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputInt("##ID", &id, 1, 16,
                            ImGuiInputTextFlags_CharsHexadecimal)) {
          if (id >= 0 && id <= 0xFFF && obj.id_ != id) {
            (void)ChangeObjectType(obj_idx, id);
          }
        }

        gui::EndPropertyTable();
      }

      ImGui::Spacing();

      const bool uses_room_stream = UsesRoomObjectStream(obj);
      const auto semantics = GetObjectLayerSemantics(obj);
      const bool has_routine_defined_route =
          uses_room_stream &&
          semantics.render_routing != ObjectRenderRouting::kStoredPlacement;
      gui::SectionHeader(ICON_MD_LAYERS,
                         uses_room_stream ? "Object Stream" : "Special Layer",
                         theme.primary);
      bool storage_changed = false;
      if (gui::BeginPropertyTable("##LayerProps")) {
        if (uses_room_stream) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text("Draws To");
          ImGui::TableNextColumn();
          if (has_routine_defined_route) {
            ImGui::TextColored(theme.warning, "%s",
                               ObjectRenderRoutingDisplayLabel(semantics));
          } else {
            ImGui::Text("%s", ObjectRenderRoutingDisplayLabel(semantics));
          }
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%s", uses_room_stream ? "Stream" : "Selector");
        ImGui::TableNextColumn();
        int layer = obj.GetLayerValue();
        ImGui::SetNextItemWidth(-1);
        const char* choices = uses_room_stream
                                  ? "Primary\0BG2 overlay\0BG1 overlay\0"
                                  : "Upper layer (BG1)\0Lower layer (BG2)\0";
        if (ImGui::Combo("##Layer", &layer, choices)) {
          if (obj.GetLayerValue() != layer) {
            storage_changed = ChangeObjectLayer(obj_idx, layer).ok();
          }
        }
        if (has_routine_defined_route) {
          ImGui::SameLine();
          gui::HelpMarker(
              "This object's draw routine defines its render route. Its object "
              "stream still controls draw order and ROM serialization.");
        }

        gui::EndPropertyTable();
      }
      if (storage_changed) {
        return;
      }

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();

      // ========== Actions Section ==========
      float button_width = (ImGui::GetContentRegionAvail().x - 8) / 2;

      gui::StyleColorGuard delete_btn_guard(
          {{ImGuiCol_Button, theme.agent.status_error.Darker(0.15f)},
           {ImGuiCol_ButtonHovered, theme.agent.status_error}});
      if (ImGui::Button(ICON_MD_DELETE " Delete", ImVec2(button_width, 0))) {
        auto status = DeleteObject(obj_idx);
        (void)status;
      }

      ImGui::SameLine();

      if (ImGui::Button(ICON_MD_CONTENT_COPY " Duplicate",
                        ImVec2(button_width, 0))) {
        (void)DuplicateObject(obj_idx, /*offset_x=*/1, /*offset_y=*/0);
      }
    }
  } else {
    // ========== Multiple Selection Mode ==========
    ImGui::TextColored(theme.warning,
                       ICON_MD_SELECT_ALL " %zu objects selected",
                       selection_state_.selected_objects.size());

    ImGui::Spacing();

    bool has_room_stream_object = false;
    bool has_special_table_object = false;
    bool has_editable_size_object = false;
    for (size_t index : selection_state_.selected_objects) {
      if (index >= current_room_->GetTileObjectCount()) {
        continue;
      }
      const auto& object = current_room_->GetTileObject(index);
      if (UsesRoomObjectStream(object)) {
        has_room_stream_object = true;
      } else {
        has_special_table_object = true;
      }
      has_editable_size_object |= IsRoomObjectSizeEditable(object.id_);
    }

    if (has_special_table_object) {
      gui::SectionHeader(
          ICON_MD_LAYERS,
          has_room_stream_object ? "Batch Placement" : "Batch Special Layer",
          theme.primary);
      if (has_room_stream_object) {
        ImGui::TextWrapped(
            "Mixed selection: values apply as object streams to room objects "
            "and special draw-layer selectors to torches/blocks.");
      }
      static int batch_special_layer = 0;
      batch_special_layer = std::clamp(batch_special_layer, 0, 1);
      ImGui::SetNextItemWidth(-1);
      const char* choices = has_room_stream_object
                                ? "Primary / Upper layer (BG1)\0BG2 overlay / "
                                  "Lower layer (BG2)\0"
                                : "Upper layer (BG1)\0Lower layer (BG2)\0";
      if (ImGui::Combo("##BatchSpecialLayer", &batch_special_layer, choices)) {
        BatchChangeObjectLayer(selection_state_.selected_objects,
                               batch_special_layer);
      }
    } else {
      gui::SectionHeader(ICON_MD_LAYERS, "Batch Object Stream", theme.primary);
      static int batch_stream = 0;
      ImGui::SetNextItemWidth(-1);
      if (ImGui::Combo("##BatchStream", &batch_stream,
                       "Primary\0BG2 overlay\0BG1 overlay\0")) {
        BatchChangeObjectLayer(selection_state_.selected_objects, batch_stream);
      }
    }

    ImGui::Spacing();

    // ========== Batch Size ==========
    gui::SectionHeader(ICON_MD_ASPECT_RATIO, "Batch Size", theme.primary);
    static int batch_size = 0x02;
    ImGui::SetNextItemWidth(-1);
    {
      gui::DisabledScope disable_size(!has_editable_size_object);
      if (ImGui::InputInt("##BatchSize", &batch_size, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal)) {
        batch_size = std::clamp(batch_size, 0, 15);
        BatchResizeObjects(selection_state_.selected_objects, batch_size);
      }
    }

    ImGui::Spacing();

    // ========== Nudge Section ==========
    gui::SectionHeader(ICON_MD_OPEN_WITH, "Nudge", theme.primary);
    float nudge_btn_size = (ImGui::GetContentRegionAvail().x - 24) / 4;
    if (ImGui::Button(ICON_MD_ARROW_BACK, ImVec2(nudge_btn_size, 0))) {
      BatchMoveObjects(selection_state_.selected_objects, -1, 0);
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_ARROW_UPWARD, ImVec2(nudge_btn_size, 0))) {
      BatchMoveObjects(selection_state_.selected_objects, 0, -1);
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_ARROW_DOWNWARD, ImVec2(nudge_btn_size, 0))) {
      BatchMoveObjects(selection_state_.selected_objects, 0, 1);
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_ARROW_FORWARD, ImVec2(nudge_btn_size, 0))) {
      BatchMoveObjects(selection_state_.selected_objects, 1, 0);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ========== Actions ==========
    float button_width = (ImGui::GetContentRegionAvail().x - 8) / 2;

    gui::StyleColorGuard delete_all_btn_guard(
        {{ImGuiCol_Button, theme.agent.status_error.Darker(0.15f)},
         {ImGuiCol_ButtonHovered, theme.agent.status_error}});
    if (ImGui::Button(ICON_MD_DELETE_SWEEP " Delete All",
                      ImVec2(button_width, 0))) {
      auto status = DeleteSelectedObjects();
      (void)status;
    }

    ImGui::SameLine();

    if (ImGui::Button(ICON_MD_DESELECT " Clear Selection",
                      ImVec2(button_width, 0))) {
      auto status = ClearSelection();
      (void)status;
    }
  }
}

void DungeonObjectEditor::RenderLayerControls() {
  ImGui::Begin("Layer Controls");

  // Current layer selection
  ImGui::Text("Current Layer:");
  ImGui::RadioButton("Layer 0", &editing_state_.current_layer, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Layer 1", &editing_state_.current_layer, 1);
  ImGui::SameLine();
  ImGui::RadioButton("Layer 2", &editing_state_.current_layer, 2);

  ImGui::Separator();

  // Layer visibility toggles
  static bool layer_visible[3] = {true, true, true};
  ImGui::Text("Layer Visibility:");
  ImGui::Checkbox("Show Layer 0", &layer_visible[0]);
  ImGui::Checkbox("Show Layer 1", &layer_visible[1]);
  ImGui::Checkbox("Show Layer 2", &layer_visible[2]);

  ImGui::Separator();

  // Layer colors
  ImGui::Checkbox("Show Layer Colors", &config_.show_layer_colors);
  if (config_.show_layer_colors) {
    ImGui::ColorEdit4("Layer 0 Tint", (float*)&config_.layer0_color);
    ImGui::ColorEdit4("Layer 1 Tint", (float*)&config_.layer1_color);
    ImGui::ColorEdit4("Layer 2 Tint", (float*)&config_.layer2_color);
  }

  ImGui::Separator();

  // Object counts per layer
  if (current_room_) {
    int count0 = 0, count1 = 0, count2 = 0;
    for (const auto& obj : current_room_->GetTileObjects()) {
      switch (obj.GetLayerValue()) {
        case 0:
          count0++;
          break;
        case 1:
          count1++;
          break;
        case 2:
          count2++;
          break;
      }
    }
    ImGui::Text("Layer 0: %d objects", count0);
    ImGui::Text("Layer 1: %d objects", count1);
    ImGui::Text("Layer 2: %d objects", count2);
  }

  ImGui::End();
}

}  // namespace zelda3
}  // namespace yaze
