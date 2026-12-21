#include "app/editor/overworld/entity/entity.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string>

#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/popup_id.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui.h"
#include "util/hex.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze {
namespace editor {

using ImGui::BeginChild;
using ImGui::Button;
using ImGui::Checkbox;
using ImGui::EndChild;
using ImGui::SameLine;
using ImGui::Selectable;
using ImGui::Text;

constexpr float kInputFieldSize = 30.f;

bool IsMouseHoveringOverEntity(const zelda3::GameEntity& entity,
                               ImVec2 canvas_p0, ImVec2 scrolling,
                               float scale) {
  // Get the mouse position relative to the canvas
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(io.MousePos.x - origin.x, io.MousePos.y - origin.y);

  // Scale entity bounds to match canvas zoom level
  float scaled_x = entity.x_ * scale;
  float scaled_y = entity.y_ * scale;
  float scaled_size = 16.0f * scale;

  // Check if the mouse is hovering over the scaled entity bounds
  return mouse_pos.x >= scaled_x && mouse_pos.x <= scaled_x + scaled_size &&
         mouse_pos.y >= scaled_y && mouse_pos.y <= scaled_y + scaled_size;
}

bool IsMouseHoveringOverEntity(const zelda3::GameEntity& entity,
                               const gui::CanvasRuntime& rt) {
  // Use runtime geometry to compute mouse position relative to canvas
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 origin(rt.canvas_p0.x + rt.scrolling.x,
                      rt.canvas_p0.y + rt.scrolling.y);
  const ImVec2 mouse_pos(io.MousePos.x - origin.x, io.MousePos.y - origin.y);

  // Scale entity bounds to match canvas zoom level
  float scaled_x = entity.x_ * rt.scale;
  float scaled_y = entity.y_ * rt.scale;
  float scaled_size = 16.0f * rt.scale;

  // Check if the mouse is hovering over the scaled entity bounds
  return mouse_pos.x >= scaled_x && mouse_pos.x <= scaled_x + scaled_size &&
         mouse_pos.y >= scaled_y && mouse_pos.y <= scaled_y + scaled_size;
}

void MoveEntityOnGrid(zelda3::GameEntity* entity, ImVec2 canvas_p0,
                      ImVec2 scrolling, bool free_movement, float scale) {
  // Get the mouse position relative to the canvas
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 origin(canvas_p0.x + scrolling.x, canvas_p0.y + scrolling.y);
  const ImVec2 mouse_pos(io.MousePos.x - origin.x, io.MousePos.y - origin.y);

  // Convert screen position to world position accounting for scale
  float world_x = mouse_pos.x / scale;
  float world_y = mouse_pos.y / scale;

  // Calculate the new position on the 16x16 or 8x8 grid (in world coordinates)
  // Overworld sprite records encode positions in 16-pixel units, even when
  // the general entity free-movement modifier is held.
  int grid_size =
      free_movement && entity->entity_type_ != zelda3::GameEntity::kSprite ? 8
                                                                           : 16;
  int new_x = static_cast<int>(world_x) / grid_size * grid_size;
  int new_y = static_cast<int>(world_y) / grid_size * grid_size;

  // Update the entity position
  entity->set_x(new_x);
  entity->set_y(new_y);
}

bool DrawOverworldEntrancePopup(zelda3::OverworldEntrance& entrance,
                                bool allow_hole_toggle,
                                const char* hole_lock_reason) {
  bool set_done = false;

  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Entrance Editor")
              .c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) {
      // Reset state if needed
    }

    ImGui::Text(tr("Entrance ID: %d"), entrance.entrance_id_);
    ImGui::Separator();

    gui::InputHexWord("Map ID", &entrance.map_id_);
    gui::InputHexByte("Entrance ID", &entrance.entrance_id_,
                      kInputFieldSize + 20);
    gui::InputHex("X Position", &entrance.x_);
    gui::InputHex("Y Position", &entrance.y_);

    {
      gui::DisabledScope disabled(!allow_hole_toggle);
      ImGui::Checkbox(tr("Is hole?"), &entrance.is_hole_);
    }
    if (!allow_hole_toggle && hole_lock_reason != nullptr &&
        hole_lock_reason[0] != '\0' &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", hole_lock_reason);
    }

    ImGui::Separator();

    if (Button(tr("Save"))) {
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (Button(tr("Delete"))) {
      entrance.deleted = true;
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (Button(tr("Cancel"))) {
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }
  return set_done;
}

bool DrawExitEditorPopup(zelda3::OverworldExit& exit,
                         ExitEditorPopupState* state,
                         const zelda3::Overworld* overworld) {
  if (!state) {
    return false;
  }
  bool set_done = false;
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Exit Editor").c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) {
      state->ResetFrom(exit, overworld);
    } else if (exit.door_type_1_ != state->synced_door_type_1 ||
               exit.door_type_2_ != state->synced_door_type_2) {
      state->SyncDoorOverlayFrom(exit, overworld);
    }

    gui::InputHexWord("Room", &exit.room_id_);
    SameLine();
    ImGui::Text("Row: %02X", exit.entity_id_);
    gui::InputHexWord("Map", &exit.map_id_);
    SameLine();
    Checkbox(tr("Automatic"), &exit.is_automatic_);

    if (ImGui::BeginTable("##ExitCoordTable", 3,
                          ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("Coord");
      ImGui::TableSetupColumn("X");
      ImGui::TableSetupColumn("Y");
      ImGui::TableHeadersRow();

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(tr("Position"));
      ImGui::TableNextColumn();
      gui::InputHex("##ExitPosX", &exit.x_);
      ImGui::TableNextColumn();
      gui::InputHex("##ExitPosY", &exit.y_);

      {
        gui::DisabledScope disabled(exit.is_automatic_);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Camera"));
        ImGui::TableNextColumn();
        gui::InputHexWord("##ExitCamX", &exit.x_camera_);
        ImGui::TableNextColumn();
        gui::InputHexWord("##ExitCamY", &exit.y_camera_);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Scroll"));
        ImGui::TableNextColumn();
        gui::InputHexWord("##ExitScrollX", &exit.x_scroll_);
        ImGui::TableNextColumn();
        gui::InputHexWord("##ExitScrollY", &exit.y_scroll_);
      }
      ImGui::EndTable();
    }

    ImGui::Separator();

    Checkbox(tr("Show properties"), &state->show_properties);
    if (state->show_properties) {
      Text(tr("Deleted? %s"), exit.deleted_ ? "true" : "false");
      Text(tr("Hole? %s"), exit.is_hole_ ? "true" : "false");
      Text(tr("Auto-calc scroll/camera? %s"),
           exit.is_automatic_ ? "true" : "false");
      Text(tr("Map ID: 0x%02X"), exit.map_id_);
      Text(tr("Game coords: (%d, %d)"), exit.game_x_, exit.game_y_);
    }

    gui::TextWithSeparators("Door Overlay Position");

    const auto prev_geom = zelda3::DecodeExitDoorOverlay(exit, overworld);
    int style_idx = static_cast<int>(prev_geom.style);
    bool door_changed = false;
    door_changed |= ImGui::RadioButton(
        tr("None##ExitDoorType"), &style_idx,
        static_cast<int>(zelda3::ExitDoorOverlayStyle::kNone));
    SameLine();
    door_changed |= ImGui::RadioButton(
        tr("Wooden##ExitDoorType"), &style_idx,
        static_cast<int>(zelda3::ExitDoorOverlayStyle::kWooden));
    SameLine();
    door_changed |= ImGui::RadioButton(
        tr("Bombable##ExitDoorType"), &style_idx,
        static_cast<int>(zelda3::ExitDoorOverlayStyle::kBombable));
    SameLine();
    door_changed |= ImGui::RadioButton(
        tr("Sanctuary##ExitDoorType"), &style_idx,
        static_cast<int>(zelda3::ExitDoorOverlayStyle::kSanctuary));
    SameLine();
    door_changed |= ImGui::RadioButton(
        tr("Palace##ExitDoorType"), &style_idx,
        static_cast<int>(zelda3::ExitDoorOverlayStyle::kPalace));

    const auto target_style =
        static_cast<zelda3::ExitDoorOverlayStyle>(style_idx);
    int max_tile_x = 63, max_tile_y = 63;
    zelda3::GetExitAreaTileBounds(prev_geom.parent_map_id, overworld,
                                  &max_tile_x, &max_tile_y);
    auto* storage = ImGui::GetStateStorage();
    const auto issue_key = ImGui::GetID("##DoorPlacementIssue");
    if (ImGui::IsWindowAppearing())
      storage->SetInt(issue_key, 0);
    auto update = [&](const absl::StatusOr<zelda3::OverworldExit>& next) {
      storage->SetInt(issue_key, next.ok() ? 0 : 1);
      if (next.ok()) {
        exit.door_type_1_ = next->door_type_1_;
        exit.door_type_2_ = next->door_type_2_;
      } else {
        ImGui::SetTooltip("%s", std::string(next.status().message()).c_str());
      }
      state->SyncDoorOverlayFrom(exit, overworld);
    };
    auto snap = [&](zelda3::ExitDoorOverlayStyle style) {
      if (!overworld) {
        storage->SetInt(issue_key, 2);
        return;
      }
      update(PlanExitDoorAtPixel(exit, style, exit.x_, exit.y_, *overworld));
    };
    if (door_changed) {
      if (prev_geom.has_door() ||
          target_style == zelda3::ExitDoorOverlayStyle::kNone)
        update(PlanExitDoorStyle(exit, target_style, state->x_pos, state->y_pos,
                                 max_tile_x, max_tile_y));
      else
        snap(target_style);
    }

    const auto current_geom = zelda3::DecodeExitDoorOverlay(exit, overworld);
    if (current_geom.has_door()) {
      const float field_width = ImGui::GetFontSize() * 5.5f;
      bool pos_changed = false;
      ImGui::SetNextItemWidth(field_width);
      pos_changed |= ImGui::InputInt("Door Tile X", &state->x_pos);
      SameLine();
      ImGui::SetNextItemWidth(field_width);
      pos_changed |= ImGui::InputInt("Door Tile Y", &state->y_pos);
      if (pos_changed) {
        update(PlanExitDoorDraw(exit, state->x_pos, state->y_pos, max_tile_x,
                                max_tile_y));
      }
      Text(tr("World px: (%d, %d)  Raw D1:$%04X D2:$%04X"),
           current_geom.world_x, current_geom.world_y, exit.door_type_1_,
           exit.door_type_2_);
    } else {
      Text(tr("Raw D1:$%04X D2:$%04X (Disabled)"), exit.door_type_1_,
           exit.door_type_2_);
    }
    if (Button(ICON_MD_MY_LOCATION " Snap Door to Exit")) {
      snap(current_geom.has_door() ? current_geom.style
                                   : zelda3::ExitDoorOverlayStyle::kWooden);
    }

    if (storage->GetInt(issue_key) == 2)
      ImGui::TextUnformatted(tr("Open a map to snap this door."));
    else if (storage->GetInt(issue_key) == 1)
      ImGui::TextUnformatted(
          tr("Door unchanged. Check its bounds and return record."));

    Checkbox(tr("Special exit"), &state->special_exit);
    if (state->special_exit) {
      gui::InputHex("Center X", &state->center_x);

      gui::InputHex("Center Y", &state->center_y);
      gui::InputHex("Unk1", &state->unk1);
      gui::InputHex("Unk2", &state->unk2);

      gui::InputHex("Link's posture", &state->link_posture);
      gui::InputHex("Sprite GFX", &state->sprite_gfx);
      gui::InputHex("BG GFX", &state->bg_gfx);
      gui::InputHex("Palette", &state->palette);
      gui::InputHex("Spr Pal", &state->spr_pal);

      gui::InputHex("Top", &state->top);
      gui::InputHex("Bottom", &state->bottom);
      gui::InputHex("Left", &state->left);
      gui::InputHex("Right", &state->right);

      gui::InputHex("Left edge of map", &state->left_edge_of_map);
    }

    if (Button(ICON_MD_DONE)) {
      set_done = true;  // FIX: Save changes when Done is clicked
      ImGui::CloseCurrentPopup();
    }

    SameLine();

    if (Button(ICON_MD_CANCEL)) {
      // FIX: Discard changes - don't set set_done
      ImGui::CloseCurrentPopup();
    }

    SameLine();
    if (Button(ICON_MD_DELETE)) {
      exit.deleted_ = true;
      set_done = true;  // FIX: Save deletion when Delete is clicked
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }

  return set_done;
}

bool DrawItemEditorPopup(zelda3::OverworldItem& item) {
  bool set_done = false;
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Item Editor").c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    BeginChild("ScrollRegion", ImVec2(150, 150), ImGuiChildFlags_Borders,
               ImGuiWindowFlags_AlwaysVerticalScrollbar);
    ImGui::BeginGroup();
    for (size_t i = 0; i < zelda3::kSecretItemNames.size(); i++) {
      if (Selectable(zelda3::kSecretItemNames[i].c_str(), item.id_ == i)) {
        item.id_ = i;
        item.entity_id_ = i;
        item.UpdateMapProperties(item.room_map_id_, nullptr);
      }
    }
    ImGui::EndGroup();
    EndChild();

    if (Button(ICON_MD_DONE)) {
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_CLOSE)) {
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_DELETE)) {
      item.deleted = true;
      set_done = true;
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }
  return set_done;
}

std::vector<SpriteItem> BuildSpriteTableItems(
    const zelda3::ResourceLabelProvider& labels) {
  std::vector<SpriteItem> items;
  items.reserve(256);
  for (int i = 0; i < 256; ++i) {
    std::string name = labels.GetLabel(zelda3::ResourceType::kSprite, i);
    // The vanilla table is "XX Name"; the picker already has an ID column.
    if (name.size() > 3 && std::isxdigit(static_cast<unsigned char>(name[0])) &&
        std::isxdigit(static_cast<unsigned char>(name[1])) && name[2] == ' ') {
      name.erase(0, 3);
    }
    items.push_back(SpriteItem{i, std::move(name)});
  }
  return items;
}

void DrawSpriteTable(std::function<void(int)> onSpriteSelect, int& selected_id,
                     SpriteTableState* state) {
  if (!state) {
    return;
  }

  // Names come from the label provider so project/registry labels show up here
  // (this table used to read the vanilla kSpriteDefaultNames array and cache it
  // forever). Refresh names in place on every draw so a project switch or
  // label edit is picked up without losing the user's sort order.
  {
    const auto fresh = BuildSpriteTableItems(zelda3::GetResourceLabels());
    if (state->items.size() != fresh.size()) {
      state->items = fresh;
    } else {
      for (auto& item : state->items) {
        item.name = fresh[item.id].name;
      }
    }
  }

  ImGui::SetNextItemWidth(gui::ScaledPx(180));
  state->filter.Draw("Filter");

  if (ImGui::BeginTable("##sprites", 2,
                        ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                            ImGuiTableColumnFlags_DefaultSort, 0.0f,
                            SpriteItemColumnID_ID);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Name"), "name").c_str(), 0,
                            0.0f, SpriteItemColumnID_Name);
    ImGui::TableHeadersRow();

    // Handle sorting
    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
      if (sort_specs->SpecsDirty) {
        SpriteItem::SortWithSortSpecs(sort_specs, state->items);
        sort_specs->SpecsDirty = false;
      }
    }

    // Display filtered and sorted items
    for (const auto& item : state->items) {
      if (state->filter.PassFilter(item.name.c_str())) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        Text("%d", item.id);
        ImGui::TableSetColumnIndex(1);

        if (Selectable(item.name.c_str(), selected_id == item.id,
                       ImGuiSelectableFlags_SpanAllColumns)) {
          selected_id = item.id;
          onSpriteSelect(item.id);
        }
      }
    }
    ImGui::EndTable();
  }
}

bool DrawSpriteEditorPopup(zelda3::Sprite& sprite,
                           SpriteEditorPopupState* state) {
  if (!state) {
    return false;
  }
  bool set_done = false;
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor")
              .c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) {
      state->selected_id = sprite.id();
    }

    BeginChild("ScrollRegion", ImVec2(350, 350), ImGuiChildFlags_Borders,
               ImGuiWindowFlags_AlwaysVerticalScrollbar);
    ImGui::BeginGroup();
    Text("%s", sprite.name().c_str());

    DrawSpriteTable(
        [&sprite](int id) {
          sprite.set_id(id);
          sprite.UpdateMapProperties(sprite.map_id(), nullptr);
        },
        state->selected_id, &state->table);
    ImGui::EndGroup();
    EndChild();

    if (!state->placement_warning.empty()) {
      gui::StyleColorGuard warn_text(ImGuiCol_Text, gui::GetWarningVec4());
      ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 350.0f);
      ImGui::TextWrapped(ICON_MD_WARNING " %s",
                         state->placement_warning.c_str());
      ImGui::PopTextWrapPos();
    }

    if (Button(ICON_MD_DONE)) {
      set_done = true;  // FIX: Save changes when Done is clicked
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_CLOSE)) {
      // FIX: Discard changes - don't set set_done
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_DELETE)) {
      sprite.set_deleted(true);
      set_done = true;  // FIX: Save deletion when Delete is clicked
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }
  return set_done;
}

bool DrawDiggableTilesEditorPopup(
    zelda3::DiggableTiles* diggable_tiles,
    const std::vector<gfx::Tile16>& tiles16,
    const std::array<uint8_t, 0x200>& all_tiles_types,
    DiggableTilesEditorPopupState* state) {
  if (!diggable_tiles || !state) {
    return false;
  }
  bool set_done = false;

  if (ImGui::BeginPopupModal(gui::MakePopupId(gui::EditorNames::kOverworld,
                                              "Diggable Tiles Editor")
                                 .c_str(),
                             NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) {
      state->export_message.clear();
      state->custom_addrs_initialized = false;
    }

    // Stats header
    int diggable_count = diggable_tiles->GetDiggableCount();
    Text(tr("Diggable Tiles: %d / 512"), diggable_count);
    ImGui::Separator();

    // Filter
    ImGui::SetNextItemWidth(gui::ScaledPx(200));
    state->filter.Draw("Filter by Tile ID");
    SameLine();
    if (Button(tr("Clear Filter"))) {
      state->filter.Clear();
    }

    // Scrollable tile list
    BeginChild("TileList", ImVec2(400, 300), ImGuiChildFlags_Borders,
               ImGuiWindowFlags_AlwaysVerticalScrollbar);

    // Display tiles in a grid-like format
    int cols = 8;
    int col = 0;
    for (uint16_t tile_id = 0;
         tile_id < zelda3::kMaxDiggableTileId && tile_id < tiles16.size();
         ++tile_id) {
      char id_str[16];
      snprintf(id_str, sizeof(id_str), "$%03X", tile_id);

      if (!state->filter.PassFilter(id_str)) {
        continue;
      }

      bool is_diggable = diggable_tiles->IsDiggable(tile_id);
      bool would_be_diggable = zelda3::DiggableTiles::IsTile16Diggable(
          tiles16[tile_id], all_tiles_types);

      // Color coding: green if auto-detected, yellow if manually set
      std::optional<gui::StyleColorGuard> dig_color;
      if (is_diggable) {
        dig_color.emplace(ImGuiCol_Text, would_be_diggable
                                             ? gui::GetSuccessColor()
                                             : gui::GetWarningColor());
      }

      if (Checkbox(id_str, &is_diggable)) {
        diggable_tiles->SetDiggable(tile_id, is_diggable);
      }

      dig_color.reset();

      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Tile $%03X - %s"), tile_id,
                          would_be_diggable ? "Auto-detected as diggable"
                                            : "Manually configured");
      }

      col++;
      if (col < cols) {
        SameLine();
      } else {
        col = 0;
      }
    }

    EndChild();

    ImGui::Separator();

    // Action buttons
    if (Button(ICON_MD_AUTO_FIX_HIGH " Auto-Detect")) {
      diggable_tiles->Clear();
      for (uint16_t tile_id = 0;
           tile_id < zelda3::kMaxDiggableTileId && tile_id < tiles16.size();
           ++tile_id) {
        if (zelda3::DiggableTiles::IsTile16Diggable(tiles16[tile_id],
                                                    all_tiles_types)) {
          diggable_tiles->SetDiggable(tile_id, true);
        }
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Set diggable status based on tile types.\n"
             "A tile is diggable if all 4 component tiles\n"
             "have type 0x48 or 0x4A (diggable ground)."));
    }

    SameLine();
    if (Button(ICON_MD_RESTART_ALT " Vanilla Defaults")) {
      diggable_tiles->SetVanillaDefaults();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Reset to vanilla diggable tiles:\n$034, $035, $071, "
             "$0DA, $0E1, $0E2, $0F8, $10D, $10E, $10F"));
    }

    SameLine();
    if (Button(ICON_MD_CLEAR " Clear All")) {
      diggable_tiles->Clear();
    }

    ImGui::Separator();

    // Patch export section
    if (ImGui::CollapsingHeader(tr("ASM Patch Export"))) {
      ImGui::Indent();

      Text(tr("Patch Mode:"));
      ImGui::RadioButton(tr("Vanilla"), &state->patch_mode, 0);
      SameLine();
      ImGui::RadioButton(tr("ZS Compatible"), &state->patch_mode, 1);
      SameLine();
      ImGui::RadioButton(tr("Custom"), &state->patch_mode, 2);

      state->patch_config.use_zs_compatible_mode = (state->patch_mode == 1);

      if (state->patch_mode == 2) {
        // Custom address inputs
        if (!state->custom_addrs_initialized) {
          state->hook_addr = state->patch_config.hook_address;
          state->table_addr = state->patch_config.table_address;
          state->freespace_addr = state->patch_config.freespace_address;
          state->custom_addrs_initialized = true;
        }

        gui::InputHex("Hook Address", &state->hook_addr);
        gui::InputHex("Table Address", &state->table_addr);
        gui::InputHex("Freespace", &state->freespace_addr);

        state->patch_config.hook_address = state->hook_addr;
        state->patch_config.table_address = state->table_addr;
        state->patch_config.freespace_address = state->freespace_addr;
      }

      if (Button(ICON_MD_FILE_DOWNLOAD " Export .asm Patch")) {
        std::string patch_content = zelda3::DiggableTilesPatch::GeneratePatch(
            *diggable_tiles, state->patch_config);
        const std::string out_path = "diggable_tiles_patch.asm";
        std::ofstream out(out_path, std::ios::trunc);
        if (out.good()) {
          out << patch_content;
          out.close();
          state->export_message = "Exported patch to " + out_path;
        } else {
          state->export_message = "Failed to write " + out_path;
        }
      }
      if (!state->export_message.empty()) {
        ImGui::TextWrapped("%s", state->export_message.c_str());
      }

      ImGui::Unindent();
    }

    ImGui::Separator();

    // Save/Cancel buttons
    if (Button(ICON_MD_DONE " Save")) {
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_CANCEL " Cancel")) {
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }

  return set_done;
}

}  // namespace editor
}  // namespace yaze
