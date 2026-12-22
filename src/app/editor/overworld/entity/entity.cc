#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/overworld_entity_labels.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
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

namespace {

// Strips the vanilla "XX " id prefix from a label, if present.
std::string StripIdPrefix(std::string name) {
  if (name.size() > 3 && std::isxdigit(static_cast<unsigned char>(name[0])) &&
      std::isxdigit(static_cast<unsigned char>(name[1])) && name[2] == ' ') {
    name.erase(0, 3);
  }
  return name;
}

// Do not consume the next-window hint on an unrelated popup. Grow toward
// the center when opening near a viewport edge, then allow normal movement.
void PlaceEntityEditor(const char* name) {
  const auto id = gui::MakePopupId(gui::EditorNames::kOverworld, name);
  if (!ImGui::IsPopupOpen(id.c_str()))
    return;
  const auto* view = ImGui::GetMainViewport();
  const auto pos = ImGui::GetMousePos();
  if (!ImGui::IsMousePosValid(&pos))
    return;
  const auto center = view->GetWorkCenter();
  ImGui::SetNextWindowPos(
      pos, ImGuiCond_Appearing,
      ImVec2(pos.x > center.x ? 1.f : 0.f, pos.y > center.y ? 1.f : 0.f));
  ImGui::SetNextWindowSizeConstraints(
      ImVec2(0, 0), ImVec2(view->WorkSize.x * 0.95f, view->WorkSize.y * 0.95f));
}

void DrawEntityHeader(const char* label, int id, int id_digits) {
  if (id_digits >= 4) {
    ImGui::Text("%s  ($%04X)", label, id);
  } else {
    ImGui::Text("%s  ($%02X)", label, id);
  }
  ImGui::Separator();
}

// Draws a dimmed single-line detail string.
void DrawDetailLine(const char* fmt, ...) IM_FMTARGS(1);
void DrawDetailLine(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  // yaze-lint: allow-color: Theme color.
  ImGui::PushStyleColor(ImGuiCol_Text,
                        ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextV(fmt, args);
  ImGui::PopStyleColor();
  va_end(args);
}

}  // namespace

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

  PlaceEntityEditor("Entrance Editor");
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Entrance Editor")
              .c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    // Draft guard: Cancel restores the values seen when the popup opened.
    static std::optional<zelda3::OverworldEntrance> snapshot;
    if (ImGui::IsWindowAppearing()) {
      snapshot = entrance;
    }

    DrawEntityHeader(entrance.is_hole_ ? tr("Hole") : tr("Entrance"),
                     static_cast<int>(entrance.entrance_id_), 2);
    ImGui::TextWrapped(
        "%s", OverworldEntranceDisplayName(entrance.entrance_id_).c_str());
    DrawDetailLine("Area $%02X  |  pixel (%d, %d)  |  tile (%d, %d)",
                   static_cast<int>(entrance.map_id_),
                   static_cast<int>(entrance.x_), static_cast<int>(entrance.y_),
                   static_cast<int>(entrance.x_) / 16,
                   static_cast<int>(entrance.y_) / 16);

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
      if (snapshot.has_value()) {
        entrance = *snapshot;
      }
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
  PlaceEntityEditor("Exit Editor");
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Exit Editor").c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::optional<zelda3::OverworldExit> snapshot;
    if (ImGui::IsWindowAppearing()) {
      snapshot = exit;
      state->ResetFrom(exit, overworld);
    } else if (exit.door_type_1_ != state->synced_door_type_1 ||
               exit.door_type_2_ != state->synced_door_type_2) {
      state->SyncDoorOverlayFrom(exit, overworld);
    }

    DrawEntityHeader(tr("Exit"), static_cast<int>(exit.entity_id_), 2);
    if (const auto room = OverworldExitDisplayName(exit.room_id_))
      ImGui::TextWrapped("%s", room->c_str());
    DrawDetailLine("To room $%04X  |  from area $%02X  |  pixel (%d, %d)",
                   static_cast<int>(exit.room_id_),
                   static_cast<int>(exit.map_id_), static_cast<int>(exit.x_),
                   static_cast<int>(exit.y_));

    gui::InputHexWord("Room", &exit.room_id_);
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
      // Discard changes: restore the draft and don't set set_done.
      if (snapshot.has_value()) {
        exit = *snapshot;
      }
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
  PlaceEntityEditor("Item Editor");
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Item Editor").c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::optional<zelda3::OverworldItem> snapshot;
    static ImGuiTextFilter item_filter;
    if (ImGui::IsWindowAppearing()) {
      snapshot = item;
      item_filter.Clear();
    }

    const size_t current_id = static_cast<size_t>(item.id_);
    DrawEntityHeader(current_id < zelda3::kSecretItemNames.size()
                         ? zelda3::kSecretItemNames[current_id].c_str()
                         : tr("Unknown item"),
                     static_cast<int>(item.id_), 2);
    DrawDetailLine("Area $%02X  |  pixel (%d, %d)",
                   static_cast<int>(item.room_map_id_),
                   static_cast<int>(item.x_), static_cast<int>(item.y_));
    ImGui::SetNextItemWidth(gui::ScaledPx(150));
    item_filter.Draw("Filter");

    BeginChild("ScrollRegion", ImVec2(gui::ScaledPx(220), gui::ScaledPx(180)),
               ImGuiChildFlags_Borders,
               ImGuiWindowFlags_AlwaysVerticalScrollbar);
    ImGui::BeginGroup();
    for (size_t i = 0; i < zelda3::kSecretItemNames.size(); i++) {
      if (!item_filter.PassFilter(zelda3::kSecretItemNames[i].c_str())) {
        continue;
      }
      char row[96];
      snprintf(row, sizeof(row), "%02X  %s", static_cast<unsigned>(i),
               zelda3::kSecretItemNames[i].c_str());
      if (Selectable(row, item.id_ == i)) {
        item.id_ = i;
        item.entity_id_ = i;
        item.UpdateMapProperties(item.room_map_id_, nullptr);
      }
    }
    ImGui::EndGroup();
    EndChild();

    if (Button(ICON_MD_DONE " Save")) {
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_CLOSE " Cancel")) {
      if (snapshot.has_value()) {
        item = *snapshot;
      }
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_DELETE " Delete")) {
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
    // The vanilla table is "XX Name"; the picker already has an ID column.
    std::string name =
        StripIdPrefix(labels.GetLabel(zelda3::ResourceType::kSprite, i));
    items.push_back(SpriteItem{i, std::move(name)});
  }
  return items;
}

const char* SpritePickerViewLabel(SpritePickerView view) {
  switch (view) {
    case SpritePickerView::kPlaceable:
      return "Placeable";
    case SpritePickerView::kHere:
      return "Here";
    case SpritePickerView::kIncompatible:
      return "Incompatible";
    case SpritePickerView::kUnknown:
      return "Unknown";
    case SpritePickerView::kAll:
      return "All";
  }
  return "";
}

bool SpritePickerViewIncludes(const SpritePickerModel& model,
                              SpritePickerView view, int id) {
  if (view == SpritePickerView::kAll) {
    return true;
  }
  if (view == SpritePickerView::kHere) {
    return std::any_of(model.here.begin(), model.here.end(),
                       [id](const SpriteHereEntry& e) { return e.id == id; });
  }
  const auto* assessment = model.For(id);
  if (assessment == nullptr) {
    return false;
  }
  switch (view) {
    case SpritePickerView::kPlaceable:
      return assessment->cls == SpritePlacementClass::kPlaceable;
    case SpritePickerView::kIncompatible:
      return assessment->cls == SpritePlacementClass::kIncompatible;
    case SpritePickerView::kUnknown:
      return assessment->cls == SpritePlacementClass::kUnknown;
    default:
      return false;
  }
}

namespace {

int PickerViewCount(const SpritePickerModel& model, SpritePickerView view) {
  switch (view) {
    case SpritePickerView::kPlaceable:
      return model.placeable_count;
    case SpritePickerView::kHere:
      return static_cast<int>(model.here.size());
    case SpritePickerView::kIncompatible:
      return model.incompatible_count;
    case SpritePickerView::kUnknown:
      return model.unknown_count;
    case SpritePickerView::kAll:
      return static_cast<int>(model.assessments.size());
  }
  return 0;
}

}  // namespace

namespace {

const zelda3::SpriteDirectoryEntry* FindCatalogEntry(
    const std::map<int, zelda3::SpriteDirectoryEntry>* catalog, int sprite_id) {
  if (!catalog) {
    return nullptr;
  }
  const auto it = catalog->find(sprite_id);
  return it != catalog->end() ? &it->second : nullptr;
}

}  // namespace

std::string FormatSpriteSubtypeLabel(const zelda3::SpriteDirectoryEntry* entry,
                                     int subtype) {
  if (entry != nullptr && !entry->variants.empty()) {
    std::vector<std::string> labels;
    for (const auto& variant : entry->variants) {
      if (variant.subtype != subtype || variant.label.empty()) {
        continue;
      }
      if (std::find(labels.begin(), labels.end(), variant.label) ==
          labels.end()) {
        labels.push_back(variant.label);
      }
    }
    if (!labels.empty()) {
      std::string joined = labels[0];
      if (labels.size() > 1) {
        absl::StrAppend(&joined, " / ", labels[1]);
      }
      if (labels.size() > 2) {
        absl::StrAppend(&joined, " (+", labels.size() - 2, ")");
      }
      return absl::StrFormat("Subtype $%02X  %s", subtype, joined);
    }
  }
  return absl::StrFormat("Subtype %d ($%02X)", subtype, subtype);
}

std::string FormatSpriteSubtypeTooltipSummary(
    const zelda3::SpriteDirectoryEntry* entry, size_t max_shown) {
  if (entry == nullptr || entry->variants.empty()) {
    return {};
  }
  const size_t total = entry->variants.size();
  const size_t shown = std::min(total, max_shown);
  std::string out =
      absl::StrFormat("%zu subtype%s:", total, total == 1 ? "" : "s");
  for (size_t i = 0; i < shown; ++i) {
    const auto& v = entry->variants[i];
    absl::StrAppend(&out, absl::StrFormat("\n  $%02X  %s", v.subtype, v.label));
  }
  if (total > shown) {
    absl::StrAppend(&out,
                    absl::StrFormat("\n  ... (+%zu more)", total - shown));
  }
  return out;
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

  const SpritePickerModel* model =
      (state->picker != nullptr && state->picker->valid) ? state->picker
                                                         : nullptr;

  if (model != nullptr) {
    static constexpr SpritePickerView kViews[] = {
        SpritePickerView::kPlaceable, SpritePickerView::kHere,
        SpritePickerView::kIncompatible, SpritePickerView::kUnknown,
        SpritePickerView::kAll};
    // Wrap the view tabs instead of clipping them: a 300-535px window fits two
    // to four per row, so every count stays visible without horizontal scroll.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (size_t i = 0; i < std::size(kViews); ++i) {
      const std::string label = absl::StrFormat(
          "%s %d##spview%d", SpritePickerViewLabel(kViews[i]),
          PickerViewCount(*model, kViews[i]), static_cast<int>(i));
      if (i > 0) {
        const float item_width =
            ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
            ImGui::CalcTextSize(label.c_str(), nullptr, true).x;
        const float next_right =
            ImGui::GetItemRectMax().x + style.ItemSpacing.x + item_width;
        if (next_right <= row_right) {
          ImGui::SameLine();
        }
      }
      if (ImGui::RadioButton(label.c_str(), state->view == kViews[i])) {
        state->view = kViews[i];
      }
    }
  }

  // Leave room for the "Filter" label so the box never runs off a narrow dock.
  ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x -
                                         ImGui::CalcTextSize("Filter").x -
                                         ImGui::GetStyle().ItemInnerSpacing.x,
                                     gui::ScaledPx(80), gui::ScaledPx(180)));
  state->filter.Draw("Filter");

  const float thumb = ImGui::GetTextLineHeight() * 1.6f;
  // With map context the picker shows thumbnail + name only. DefaultHide on a
  // column of a non-Hideable table did not collapse it (the ID column kept a
  // wide stretch share), so the ID column simply is not part of that table.
  const bool show_id_column = model == nullptr;
  if (ImGui::BeginTable(show_id_column ? "##sprites" : "##sprites_ctx",
                        show_id_column ? 2 : 1,
                        ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_SizingStretchProp)) {
    if (show_id_column) {
      ImGui::TableSetupColumn(
          gui::ColumnLabel(tr("ID"), "id").c_str(),
          ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_WidthFixed,
          gui::ScaledPx(48), SpriteItemColumnID_ID);
    }
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Name"), "name").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.0f,
                            SpriteItemColumnID_Name);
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
      if (model != nullptr &&
          !SpritePickerViewIncludes(*model, state->view, item.id)) {
        continue;
      }
      if (!state->filter.PassFilter(item.name.c_str())) {
        continue;
      }
      ImGui::TableNextRow();
      if (show_id_column) {
        ImGui::TableSetColumnIndex(0);
        Text("%d", item.id);
        ImGui::TableSetColumnIndex(1);
      } else {
        ImGui::TableSetColumnIndex(0);
      }
      ImGui::PushID(item.id);

      const SpritePlacementAssessment* assessment =
          model != nullptr ? model->For(item.id) : nullptr;
      const SpriteHereEntry* here = nullptr;
      if (model != nullptr) {
        for (const auto& entry : model->here) {
          if (entry.id == item.id) {
            here = &entry;
            break;
          }
        }
      }

      bool pointer_on_thumbnail = false;
      if (model != nullptr) {
        const bool drew =
            state->draw_thumbnail && state->draw_thumbnail(item.id, thumb);
        if (!drew) {
          ImGui::Dummy(ImVec2(thumb, thumb));
        }
        // A thumbnail explains itself (e.g. "preview unavailable"); keep the
        // row tooltip from replacing it while the pointer is over the slot.
        pointer_on_thumbnail = ImGui::IsMouseHoveringRect(
            ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        ImGui::SameLine();
      }

      std::optional<gui::StyleColorGuard> tint;
      const char* marker = "";
      if (assessment != nullptr &&
          assessment->cls == SpritePlacementClass::kIncompatible) {
        tint.emplace(ImGuiCol_Text, gui::GetWarningColor());
        marker = ICON_MD_WARNING " ";
      } else if (assessment != nullptr &&
                 assessment->cls == SpritePlacementClass::kUnknown) {
        tint.emplace(ImGuiCol_Text,
                     ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        marker = ICON_MD_HELP_OUTLINE " ";
      }
      std::string row = absl::StrCat(marker, item.name);
      if (here != nullptr && here->count > 1) {
        absl::StrAppend(&row, "  x", here->count);
      }
      const bool locating = state->view == SpritePickerView::kHere &&
                            here != nullptr && state->locate;
      // Here rows pair the name with a "Use" button. They must not overlap: a
      // spanning Selectable owns hover for the whole row, so a button drawn on
      // top of it never becomes hovered. Reserve the button's width explicitly;
      // the name Selectable gets the rest of the cell and clips its label.
      const float use_width = ImGui::CalcTextSize("Use").x +
                              ImGui::GetStyle().FramePadding.x * 2.0f;
      bool row_clicked;
      if (locating) {
        const float name_width =
            std::max(1.0f, ImGui::GetContentRegionAvail().x - use_width -
                               ImGui::GetStyle().ItemSpacing.x);
        row_clicked = ImGui::Selectable(row.c_str(), selected_id == item.id, 0,
                                        ImVec2(name_width, 0.0f));
      } else {
        row_clicked = Selectable(row.c_str(), selected_id == item.id,
                                 ImGuiSelectableFlags_SpanAllColumns);
      }
      if (row_clicked) {
        if (locating) {
          state->locate(*here);
        } else {
          selected_id = item.id;
          onSpriteSelect(item.id);
        }
      }
      tint.reset();
      if (ImGui::IsItemHovered() && !pointer_on_thumbnail) {
        const std::string sub_summary = FormatSpriteSubtypeTooltipSummary(
            FindCatalogEntry(state->sprite_catalog, item.id));
        if (assessment != nullptr && !assessment->reason.empty()) {
          if (!sub_summary.empty()) {
            ImGui::SetTooltip("%s\n\n%s", assessment->reason.c_str(),
                              sub_summary.c_str());
          } else {
            ImGui::SetTooltip("%s", assessment->reason.c_str());
          }
        } else if (!sub_summary.empty()) {
          if (locating) {
            ImGui::SetTooltip("Click to find it on the map\n\n%s",
                              sub_summary.c_str());
          } else {
            ImGui::SetTooltip("%s", sub_summary.c_str());
          }
        } else if (locating) {
          ImGui::SetTooltip("%s", "Click to find it on the map");
        }
      }
      if (locating) {
        // Here rows locate on click, so replacement needs its own action, in
        // the width reserved above (cell right edge - use_width).
        ImGui::SameLine();
        if (ImGui::SmallButton("Use")) {
          selected_id = item.id;
          onSpriteSelect(item.id);
        }
      }
      ImGui::PopID();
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
  PlaceEntityEditor("Sprite Editor");
  if (ImGui::BeginPopupModal(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor")
              .c_str(),
          NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::optional<zelda3::Sprite> snapshot;
    if (ImGui::IsWindowAppearing()) {
      snapshot = sprite;
      state->selected_id = sprite.id();
    }

    DrawEntityHeader(
        StripIdPrefix(zelda3::GetResourceLabels().GetLabel(
                          zelda3::ResourceType::kSprite, sprite.id()))
            .c_str(),
        static_cast<int>(sprite.id()), 2);
    const auto* catalog_entry =
        FindCatalogEntry(state->sprite_catalog, sprite.id());
    const std::string subtype_label =
        FormatSpriteSubtypeLabel(catalog_entry, sprite.subtype());
    DrawDetailLine("%s  |  area $%02X  |  pixel (%d, %d)",
                   subtype_label.c_str(), static_cast<int>(sprite.map_id()),
                   static_cast<int>(sprite.x_), static_cast<int>(sprite.y_));
    if (catalog_entry != nullptr && !catalog_entry->variants.empty()) {
      const std::string header = absl::StrFormat(
          "Subtypes (%zu)##SpriteSubtypes", catalog_entry->variants.size());
      if (ImGui::CollapsingHeader(header.c_str())) {
        ImGui::TextDisabled(
            "Reference only: overworld sprite records have no subtype byte; "
            "runtime tables choose by area/coords.");
        if (BeginChild("##SpriteSubtypeList", ImVec2(0, 120.0f),
                       ImGuiChildFlags_Borders)) {
          for (const auto& v : catalog_entry->variants) {
            ImGui::Text("$%02X  %s", v.subtype, v.label.c_str());
            if (!v.room_scope.empty() && v.room_scope != "Any") {
              ImGui::SameLine();
              ImGui::TextDisabled("[%s]", v.room_scope.c_str());
            }
            if (ImGui::IsItemHovered() &&
                (!v.placement_notes.empty() || !v.notes.empty())) {
              ImGui::SetTooltip(
                  "%s",
                  (v.placement_notes.empty() ? v.notes : v.placement_notes)
                      .c_str());
            }
          }
        }
        EndChild();
      }
    }

    // The host fills `picker` for this map/phase; an invalid model keeps the
    // plain table.
    state->table.picker = state->picker.valid ? &state->picker : nullptr;
    const bool contextual = state->table.picker != nullptr;

    BeginChild("ScrollRegion", ImVec2(contextual ? 460.0f : 350.0f, 350),
               ImGuiChildFlags_Borders,
               ImGuiWindowFlags_AlwaysVerticalScrollbar);
    ImGui::BeginGroup();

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

    if (Button(ICON_MD_DONE " Save")) {
      set_done = true;
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_CLOSE " Cancel")) {
      // Discard changes: restore the draft and don't set set_done.
      if (snapshot.has_value()) {
        sprite = *snapshot;
      }
      ImGui::CloseCurrentPopup();
    }
    SameLine();
    if (Button(ICON_MD_DELETE " Delete")) {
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
