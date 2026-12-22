#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_selection_snapshot.h"
#include "app/editor/dungeon/inspectors/dungeon_connection_editor.h"
#include "app/editor/dungeon/inspectors/dungeon_sprite_variant_picker.h"
#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/dungeon_limits.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::editor {
namespace {

constexpr std::array<const char*, 28> kPotItemNames = {
    "Nothing",       "Green Rupee",  "Rock",         "Bee",
    "Random drop",   "Bomb (4)",     "Heart",        "Blue Rupee",
    "Key",           "Arrow (5)",    "Bomb (1)",     "Heart",
    "Magic (Small)", "Full Magic",   "Cucco",        "Green Soldier",
    "Bush Stal",     "Blue Soldier", "Landmine",     "Green Rupee",
    "Fairy",         "Heart",        "Nothing (22)", "Hole",
    "Warp",          "Staircase",    "Bombable",     "Switch"};

void DrawEntityHeader(const char* icon, const std::string& kind_and_index,
                      const std::string& hex_badge,
                      const std::string& display_name,
                      const char* extra_tag = nullptr) {
  const ImGuiStyle& style = ImGui::GetStyle();
  gui::AlignIconLabelBaseline(icon, kind_and_index.c_str(),
                              gui::SemanticColor::OnSurface,
                              /*align_to_frame_padding=*/true);
  ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
  gui::DrawAlignedHexBadge(hex_badge.c_str(), nullptr, nullptr,
                           gui::SemanticColor::Info);
  if (extra_tag != nullptr && extra_tag[0] != '\0') {
    const float tag_w = ImGui::CalcTextSize(extra_tag).x +
                        std::max(style.FramePadding.x, 6.0f) * 2.0f +
                        style.ItemInnerSpacing.x;
    if (ImGui::GetContentRegionAvail().x >= tag_w) {
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    }
    gui::DrawAlignedHexBadge(extra_tag, nullptr, nullptr,
                             gui::SemanticColor::Warning);
  }
  if (!display_name.empty()) {
    ImGui::TextWrapped("%s", display_name.c_str());
  }
}

void DrawCompactTabularReadout(const char* icon, const char* label,
                               const std::string& value) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  float needed_w = 0.0f;
  if (icon != nullptr && icon[0] != '\0') {
    needed_w += ImGui::CalcTextSize(icon).x + style.ItemInnerSpacing.x;
  }
  if (label != nullptr && label[0] != '\0') {
    needed_w += ImGui::CalcTextSize(label).x + style.ItemInnerSpacing.x;
  }
  {
    gui::ScopedTabularFont tabular;
    needed_w += ImGui::CalcTextSize(value.c_str()).x;
  }
  if (needed_w <= avail_w) {
    gui::DrawAlignedTabularReadout(icon, label, value.c_str(),
                                   gui::SemanticColor::OnSurfaceVariant,
                                   gui::SemanticColor::OnSurface);
  } else {
    gui::AlignIconLabelBaseline(icon, label,
                                gui::SemanticColor::OnSurfaceVariant,
                                /*align_to_frame_padding=*/false);
    gui::ScopedTabularFont tabular;
    ImGui::TextWrapped("%s", value.c_str());
  }
}

void PropertyLabel(const char* label) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  ImGui::TableNextColumn();
  ImGui::SetNextItemWidth(-1);
}

bool BeginProperties() {
  if (!ImGui::BeginTable(
          "##EntityProperties", 2,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
    return false;
  }
  ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 68.0f);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
  return true;
}

// Deferred text entry makes one history entry when committed. Semantic identity
// prevents an unfinished edit being applied to a different room or selection.
bool IntegerProperty(const char* label, const char* id, int& value, int maximum,
                     int step, gui::InputScalarTargetIdentity identity,
                     bool hexadecimal = false) {
  PropertyLabel(label);
  gui::IdScope property_id(id);
  const float button_width = ImGui::GetFrameHeight();
  const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
  ImGui::SetNextItemWidth(std::max(
      1.0f, ImGui::GetContentRegionAvail().x - 2 * (button_width + spacing)));
  bool changed = false;
  {
    gui::ScopedTabularFont tabular_font;
    changed = gui::InputScalarDeferred(
        "##Value", ImGuiDataType_S32, &value, hexadecimal ? "%02X" : "%d",
        hexadecimal ? ImGuiInputTextFlags_CharsHexadecimal
                    : ImGuiInputTextFlags_CharsDecimal,
        identity);
  }
  gui::AutoRegisterLastItem("input_int", id);
  ImGui::SameLine(0, spacing);
  {
    const bool at_min = value <= 0;
    gui::DisabledScope disabled(at_min);
    if (ImGui::Button("-", ImVec2(button_width, button_width))) {
      value -= step;
      changed = true;
    }
    gui::AutoRegisterLastItem("button", std::string(id) + "Decrease");
    if (at_min) {
      gui::DisabledTooltip("At minimum value");
    }
  }
  ImGui::SameLine(0, spacing);
  {
    const bool at_max = value >= maximum;
    gui::DisabledScope disabled(at_max);
    if (ImGui::Button("+", ImVec2(button_width, button_width))) {
      value += step;
      changed = true;
    }
    gui::AutoRegisterLastItem("button", std::string(id) + "Increase");
    if (at_max) {
      gui::DisabledTooltip("At maximum value");
    }
  }
  if (changed) {
    value = std::clamp(value, 0, maximum);
    value -= value % step;
  }
  return changed;
}

bool BeginChoice(const char* label, const char* id, const char* preview) {
  PropertyLabel(label);
  const bool open =
      ImGui::BeginCombo((std::string("##") + id).c_str(), preview);
  // Capture the combo itself before any popup items replace LastItemData.
  gui::AutoRegisterLastItem("combo", id);
  return open;
}

template <typename PlaceFn, typename DeleteFn>
bool DrawEntityActionRow(PlaceFn&& on_place_another, DeleteFn&& on_delete) {
  bool deleted = false;
  if (ImGui::BeginTable(
          "##EntityActions", 2,
          ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
    ImGui::TableNextColumn();
    if (ImGui::Button("Place another", ImVec2(-1, 0))) {
      on_place_another();
    }
    gui::AutoRegisterLastItem("button", "EntityPlaceAnother");
    ImGui::TableNextColumn();
    if (ImGui::Button("Delete", ImVec2(-1, 0))) {
      on_delete();
      deleted = true;
    }
    gui::AutoRegisterLastItem("button", "EntityDelete");
    ImGui::EndTable();
  }
  return deleted;
}

void DrawDoor(DungeonCanvasViewer& viewer, size_t index,
              const std::function<void(int, size_t)>& jump_to_reciprocal) {
  const auto& doors = (*viewer.rooms())[viewer.current_room_id()].GetDoors();
  if (index >= doors.size()) {
    return;
  }
  auto door = doors[index];
  const std::string door_name(zelda3::GetDoorTypeName(door.type));
  const auto [door_tile_x, door_tile_y] =
      zelda3::DoorPositionManager::PositionToRenderTileCoords(door.position,
                                                              door.direction);
  DrawEntityHeader(ICON_MD_DOOR_FRONT, absl::StrFormat("Door #%zu", index),
                   absl::StrFormat("0x%02X", static_cast<int>(door.type)),
                   door_name);
  DrawCompactTabularReadout(
      ICON_MD_PLACE, "Slot",
      absl::StrFormat("0x%02X · %d,%d tile", door.position, door_tile_x,
                      door_tile_y));
  bool changed = false;
  bool deleted = false;
  {
    gui::DisabledScope disabled(viewer.header_read_only() ||
                                !viewer.IsObjectInteractionEnabled());
    if (BeginProperties()) {
      const std::string type_preview = absl::StrFormat(
          "%s (0x%02X)", door_name, static_cast<int>(door.type));
      if (BeginChoice("Type", "DoorType", type_preview.c_str())) {
        gui::ScopedTabularFont tabular_font;
        for (auto type : zelda3::GetPlaceableDoorTypes()) {
          const auto label =
              absl::StrFormat("0x%02X  %s", static_cast<int>(type),
                              std::string(zelda3::GetDoorTypeName(type)));
          if (ImGui::Selectable(label.c_str(), door.type == type)) {
            door.type = type;
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      if (BeginChoice("Direction", "DoorDirection",
                      std::string(zelda3::GetDoorDirectionName(door.direction))
                          .c_str())) {
        for (int i = 0; i < 4; ++i) {
          const auto direction = static_cast<zelda3::DoorDirection>(i);
          if (ImGui::Selectable(
                  std::string(zelda3::GetDoorDirectionName(direction)).c_str(),
                  door.direction == direction)) {
            door.direction = direction;
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      auto position_label = [&](uint8_t position) {
        const auto [x, y] =
            zelda3::DoorPositionManager::PositionToRenderTileCoords(
                position, door.direction);
        return absl::StrFormat("0x%02X · %d, %d tile", position, x, y);
      };
      if (BeginChoice("Slot", "DoorPosition",
                      position_label(door.position).c_str())) {
        gui::ScopedTabularFont tabular_font;
        for (int i = 0; i < zelda3::DoorPositionManager::kMaxDoorPositions;
             ++i) {
          if (!zelda3::DoorPositionManager::IsValidPosition(i,
                                                            door.direction)) {
            continue;
          }
          if (ImGui::Selectable(position_label(i).c_str(),
                                door.position == i)) {
            door.position = static_cast<uint8_t>(i);
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      ImGui::EndTable();
    }
    deleted = DrawEntityActionRow(
        [&]() {
          viewer.object_interaction().SetDoorPlacementMode(true, door.type);
        },
        [&]() {
          (void)viewer.object_interaction()
              .entity_coordinator()
              .DeleteSelectedEntity();
        });
  }
  if (deleted) {
    return;
  }
  if (changed) {
    viewer.object_interaction().entity_coordinator().door_handler().UpdateDoor(
        index, door.type, door.direction, door.position);
  }
  {
    // Bulk: give every door in the room this door's type (one undo step).
    const auto& room_doors =
        (*viewer.rooms())[viewer.current_room_id()].GetDoors();
    if (index < room_doors.size() && room_doors.size() > 1) {
      const auto type = room_doors[index].type;
      gui::DisabledScope disabled(viewer.header_read_only() ||
                                  !viewer.IsObjectInteractionEnabled());
      const std::string label =
          absl::StrFormat("%s %s##DoorTypeAll", ICON_MD_DONE_ALL,
                          absl::StrFormat("Use this type for all %zu doors",
                                          room_doors.size()));
      if (ImGui::Button(label.c_str())) {
        viewer.object_interaction().SetAllDoorsType(type);
      }
      gui::AutoRegisterLastItem("button", "DoorTypeAll");
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", viewer.header_read_only()
                                    ? tr("This room is read-only.")
                                    : tr("Set every door in this room "
                                         "to this door's type. One "
                                         "undo step."));
      }
    }
  }

  ImGui::Spacing();
  const bool normal_door =
      (*viewer.rooms())[viewer.current_room_id()].GetDoors()[index].type ==
      zelda3::DoorType::NormalDoor;
  {
    gui::DisabledScope disabled(viewer.header_read_only() ||
                                !viewer.IsObjectInteractionEnabled() ||
                                !normal_door);
    if (ImGui::Button("Complete stone surround", ImVec2(-1, 0))) {
      viewer.object_interaction().entity_coordinator().CompleteDoorTrim(index);
    }
    gui::AutoRegisterLastItem("button", "CompleteDoorTrim");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", normal_door
                    ? "Add missing stone trim on the selected side and select "
                      "it "
                      "with the door.\n"
                      "Existing matching trim is reused. One Undo step."
                    : "Stone surrounds are available for ordinary doors.");
    }
  }
  const auto& trim_status =
      viewer.object_interaction().entity_coordinator().selection_edit_status();
  if (!trim_status.ok()) {
    gui::StyleColorGuard err_color(
        ImGuiCol_Text, gui::ResolveSemanticColor(gui::SemanticColor::Error));
    ImGui::TextWrapped("%s %s", ICON_MD_ERROR_OUTLINE,
                       std::string(trim_status.message()).c_str());
  }

  if (ImGui::TreeNode("Details & Encoding##DoorDetails")) {
    gui::DrawAlignedTabularReadout(
        nullptr, "Type byte",
        absl::StrFormat("0x%02X", static_cast<int>(door.type)).c_str());
    gui::DrawAlignedTabularReadout(
        nullptr, "Slot byte", absl::StrFormat("0x%02X", door.position).c_str());
    gui::DrawAlignedTabularReadout(
        nullptr, "Origin",
        absl::StrFormat("%d,%d tile (%d,%d px)", door_tile_x, door_tile_y,
                        door_tile_x * 8, door_tile_y * 8)
            .c_str());
    ImGui::TreePop();
  }

  // Re-read accepted room data inside the shared connection controls; the
  // property mutation above can reject its local candidate.
  DrawDungeonConnectionEditor(viewer, index, jump_to_reciprocal);
}

// Inline Confirm/Cancel for a raw ID/subtype edit that changes Castle guard
// jobs. The handler owns the held proposal and revalidates it (project, room,
// selection, whole roster incl. key drops) before it ever mutates. Holds no
// reference into room data, so it is safe after any mutation.
void DrawGuardEditHold(DungeonCanvasViewer& viewer, size_t index) {
  auto& handler =
      viewer.object_interaction().entity_coordinator().sprite_handler();
  const ImGuiID note_id = ImGui::GetID("GuardEditNote");
  auto* storage = ImGui::GetStateStorage();
  if (handler.guard_edit_hold() &&
      (!handler.GuardEditHoldCurrent() ||
       handler.guard_edit_hold()->index != index)) {
    handler.CancelGuardEdit();
    storage->SetBool(note_id, true);
    storage->SetBool(ImGui::GetID("GuardEditNoteFailed"), false);
  }
  if (!handler.guard_edit_hold()) {
    if (storage->GetBool(note_id)) {
      const bool failed = storage->GetBool(ImGui::GetID("GuardEditNoteFailed"));
      gui::TextMutedWrapped(
          failed ? "Guard change not applied. Nothing was edited."
                 : "The room changed while the guard change was waiting. "
                   "Nothing was edited; make the change again.");
    }
    return;
  }
  {
    gui::StyleColorGuard warn(
        ImGuiCol_Text, gui::ResolveSemanticColor(gui::SemanticColor::Warning));
    ImGui::TextWrapped(ICON_MD_WARNING
                       " This edit changes Castle guard jobs (ID 0x%02X, "
                       "subtype %d):",
                       handler.guard_edit_hold()->next.id,
                       handler.guard_edit_hold()->next.subtype);
  }
  // Bullet + TextWrapped: BulletText never wraps and clips at the panel edge.
  for (const auto& line : handler.guard_edit_hold()->lines) {
    ImGui::Bullet();
    ImGui::TextWrapped("%s", line.c_str());
  }
  if (ImGui::SmallButton("Apply change##ConfirmGuardEdit")) {
    // The hold is consumed inside ConfirmGuardEdit; `lines` is gone after it.
    const bool applied = handler.ConfirmGuardEdit();
    storage->SetBool(note_id, !applied);
    storage->SetBool(ImGui::GetID("GuardEditNoteFailed"), !applied);
    return;
  }
  gui::AutoRegisterLastItem("button", "confirm_guard_edit");
  ImGui::SameLine();
  if (ImGui::SmallButton("Cancel##CancelGuardEdit")) {
    handler.CancelGuardEdit();
    storage->SetBool(note_id, false);
  }
  gui::AutoRegisterLastItem("button", "cancel_guard_edit");
}

void DrawSprite(DungeonCanvasViewer& viewer, size_t index,
                gui::InputScalarTargetIdentity identity) {
  const auto& sprites =
      (*viewer.rooms())[viewer.current_room_id()].GetSprites();
  if (index >= sprites.size()) {
    return;
  }
  // Read fields before committing below; do not copy the sprite's graphics
  // buffers every frame or retain references across the mutation callback.
  const auto& sprite = sprites[index];
  const auto labels =
      dungeon_project_labels::LabelsForProject(viewer.project());
  const auto* entry = viewer.ProjectSpriteEntry(sprite.id());
  const DungeonSpriteVariants variants(entry);
  const auto* variant = variants.Find(sprite.subtype());
  const auto name =
      variant ? variant->label
      : entry && !entry->project_name.empty()
          ? entry->project_name
          : labels.GetLabel(zelda3::ResourceType::kSprite, sprite.id());
  DrawEntityHeader(ICON_MD_SMART_TOY, absl::StrFormat("Sprite #%zu", index),
                   absl::StrFormat("0x%02X", sprite.id()), name,
                   sprite.IsOverlord() ? "Overlord" : nullptr);
  DrawCompactTabularReadout(
      ICON_MD_GRID_ON, "Pos",
      absl::StrFormat("%d,%d tile (%d,%d px)", sprite.x(), sprite.y(),
                      sprite.x() * 16, sprite.y() * 16));

  // Surface missing sprite graphics ([SPR-GFX-001]) with direct remediation.
  if (!sprite.IsOverlord()) {
    auto& sprite_handler =
        viewer.object_interaction().entity_coordinator().sprite_handler();
    const auto load_eval =
        sprite_handler.EvaluateRoomSpriteLoad(sprite.id(), false);
    if (load_eval.has_value() &&
        load_eval->status == zelda3::SpriteLoadStatus::kMissingSheet) {
      const auto& room = (*viewer.rooms())[viewer.current_room_id()];
      const uint8_t cur_ss = room.spriteset();
      std::string needed_sheets = "required sheet";
      int req_slot = -1;
      if (load_eval->expected_primary.has_value()) {
        req_slot = load_eval->expected_primary->slot;
        std::vector<std::string> parts;
        for (uint8_t s : load_eval->expected_primary->allowed_sheets) {
          parts.push_back(absl::StrFormat("$%02X", s));
        }
        if (!parts.empty()) {
          needed_sheets = absl::StrJoin(parts, "/");
        }
      }
      ImGui::Spacing();
      {
        gui::StyleColorGuard warn_col(
            ImGuiCol_Text,
            gui::ResolveSemanticColor(gui::SemanticColor::Warning));
        if (req_slot >= 0) {
          ImGui::TextWrapped(
              "%s Missing GFX [SPR-GFX-001]: %s ($%02X) needs %s in slot %d "
              "(spriteset $%02X loads $%02X).",
              ICON_MD_WARNING, name.c_str(), sprite.id(), needed_sheets.c_str(),
              req_slot, cur_ss, load_eval->actual_primary_sheet);
        } else {
          ImGui::TextWrapped(
              "%s Missing GFX [SPR-GFX-001]: %s ($%02X) sheet not loaded by "
              "spriteset $%02X.",
              ICON_MD_WARNING, name.c_str(), sprite.id(), cur_ss);
        }
      }

      // Scan underworld spritesets (0x00..kMaxDungeonSpriteset) for compatible
      // remediations that load this sprite while keeping room peers satisfied.
      const auto* catalog = sprite_handler.ResolveSpriteRequirementsCatalog();
      struct CandidateSpriteset {
        int spriteset = 0;
        int peers_ok = 0;
        int peers_total = 0;
      };
      std::vector<CandidateSpriteset> candidates;
      if (viewer.rom() && viewer.rom()->is_loaded()) {
        std::vector<uint8_t> present_ids;
        for (const auto& s : sprites) {
          if (!s.deleted() && !s.IsOverlord()) {
            present_ids.push_back(s.id());
          }
        }
        for (int ss = 0; ss <= zelda3::kMaxDungeonSpriteset; ++ss) {
          if (ss == cur_ss) {
            continue;
          }
          auto loc_ctx = zelda3::BuildDungeonSpriteLocationContext(
              *viewer.rom(), viewer.current_room_id(), static_cast<uint8_t>(ss),
              present_ids,
              /*apply_oracle_load_overrides=*/true,
              catalog ? &catalog->contracts() : nullptr);
          if (!loc_ctx.ok()) {
            continue;
          }
          const auto target_eval = zelda3::EvaluateSpriteLocationLoad(
              sprite.id(), *loc_ctx, catalog);
          if (target_eval.status == zelda3::SpriteLoadStatus::kMissingSheet) {
            continue;
          }
          int ok_count = 0;
          for (uint8_t pid : present_ids) {
            const auto pe =
                zelda3::EvaluateSpriteLocationLoad(pid, *loc_ctx, catalog);
            if (pe.status != zelda3::SpriteLoadStatus::kMissingSheet) {
              ++ok_count;
            }
          }
          candidates.push_back(
              {ss, ok_count, static_cast<int>(present_ids.size())});
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const CandidateSpriteset& a, const CandidateSpriteset& b) {
                    if (a.peers_ok != b.peers_ok) {
                      return a.peers_ok > b.peers_ok;
                    }
                    return a.spriteset < b.spriteset;
                  });
      }

      const bool can_edit_room =
          !viewer.header_read_only() && viewer.IsObjectInteractionEnabled();
      if (!candidates.empty()) {
        ImGui::TextDisabled("Compatible spritesets:");
        const size_t show_n = std::min<size_t>(candidates.size(), 3);
        for (size_t ci = 0; ci < show_n; ++ci) {
          const auto& c = candidates[ci];
          if (ci > 0) {
            ImGui::SameLine();
          }
          const std::string btn =
              absl::StrFormat("Use $%02X (%d/%d)##FixSprSet_%02X", c.spriteset,
                              c.peers_ok, c.peers_total, c.spriteset);
          gui::DisabledScope disabled_apply(!can_edit_room);
          if (ImGui::SmallButton(btn.c_str()) && can_edit_room) {
            (void)viewer.EditRoomMetadata(
                viewer.current_room_id(),
                {.field = RoomMetadataField::kSpriteset, .value = c.spriteset});
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Switch room 0x%03X spriteset to $%02X (%d/%d room sprites "
                "satisfied). Undoable.",
                viewer.current_room_id(), c.spriteset, c.peers_ok,
                c.peers_total);
          }
        }
      } else {
        int shared_rooms = 0;
        if (viewer.rooms()) {
          for (int r = 0; r < static_cast<int>(viewer.rooms()->size()); ++r) {
            if ((*viewer.rooms())[r].spriteset() == cur_ss) {
              ++shared_rooms;
            }
          }
        }
        gui::TextMutedWrapped(
            req_slot >= 0
                ? absl::StrFormat(
                      "No underworld spriteset loads %s in slot %d "
                      "(spriteset $%02X is used by %d room%s). Needs a "
                      "spriteset slot edit or room GFX overlay.",
                      needed_sheets.c_str(), req_slot, cur_ss, shared_rooms,
                      shared_rooms == 1 ? "" : "s")
                      .c_str()
                : "No compatible underworld spriteset found. Needs a spriteset "
                  "edit or room GFX overlay.");
      }

      if (ImGui::SmallButton(ICON_MD_CONTENT_COPY
                             " Copy Fix Spec##SprGfxFix")) {
        const std::string spec = absl::StrFormat(
            "[SPR-GFX-001] Room 0x%03X Sprite 0x%02X (%s): needs %s in slot %d "
            "(room spriteset 0x%02X currently loads 0x%02X)",
            viewer.current_room_id(), sprite.id(), name.c_str(),
            needed_sheets.c_str(), req_slot, cur_ss,
            load_eval->actual_primary_sheet);
        ImGui::SetClipboardText(spec.c_str());
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Copy exact room, sprite, slot, and missing sheet spec to "
            "clipboard.");
      }
      ImGui::Spacing();
    } else if (load_eval.has_value() &&
               (load_eval->status == zelda3::SpriteLoadStatus::kExemptDynamic ||
                load_eval->status ==
                    zelda3::SpriteLoadStatus::kExemptOverride)) {
      ImGui::Spacing();
      gui::TextMutedWrapped(
          load_eval->note.empty()
              ? ICON_MD_INFO
              " Runtime dynamic GFX: tiles stream via ASM at runtime (static "
              "spriteset preview may appear blank)."
              : absl::StrFormat("%s Runtime dynamic GFX: %s", ICON_MD_INFO,
                                load_eval->note.c_str())
                    .c_str());
      ImGui::Spacing();
    }
  }
  int id = sprite.id(), x = sprite.x(), y = sprite.y();
  int subtype = sprite.subtype(), layer = sprite.layer(),
      key = sprite.key_drop();
  {
    // While a guard change waits, show and compound the proposed fields so a
    // second edit does not silently drop the first. The room is unchanged
    // until Apply; a stale hold is dropped in DrawGuardEditHold below.
    const auto& handler =
        viewer.object_interaction().entity_coordinator().sprite_handler();
    if (handler.guard_edit_hold() &&
        handler.guard_edit_hold()->index == index &&
        handler.GuardEditHoldCurrent()) {
      const auto& next = handler.guard_edit_hold()->next;
      id = next.id;
      x = next.x;
      y = next.y;
      subtype = next.subtype;
      layer = next.layer;
      key = next.key_drop;
    }
  }
  viewer.guard_view().Inspector(viewer, index);
  const ImGuiID error_id = ImGui::GetID("SpriteEditRejected");
  bool changed = DungeonSpriteVariants(viewer.ProjectSpriteEntry(id))
                     .DrawPicker(subtype, viewer.current_room_id());
  if (BeginProperties()) {
    changed |=
        IntegerProperty("ID (hex)", "SpriteId", id, 255, 1, identity, true);
    changed |= IntegerProperty("X (tile)", "SpriteX", x, 31, 1, identity);
    changed |= IntegerProperty("Y (tile)", "SpriteY", y, 31, 1, identity);
    changed |=
        IntegerProperty("Subtype", "SpriteSubtype", subtype, 31, 1, identity);
    constexpr const char* kLayers[] = {"Upper (0)", "Lower (1)"};
    if (BeginChoice("Layer", "SpriteLayer",
                    layer >= 0 && layer <= 1 ? kLayers[layer] : "Unknown")) {
      for (int i = 0; i < 2; ++i) {
        if (ImGui::Selectable(kLayers[i], layer == i)) {
          layer = i;
          changed = true;
        }
        gui::AutoRegisterLastItem(
            "selectable", i == 0 ? "SpriteLayer/Upper" : "SpriteLayer/Lower");
      }
      ImGui::EndCombo();
    }
    constexpr const char* kKeys[] = {"None", "Small key", "Big key"};
    if (BeginChoice("Key drop", "SpriteKeyDrop",
                    key >= 0 && key <= 2 ? kKeys[key] : "Unknown")) {
      for (int i = 0; i < 3; ++i) {
        if (ImGui::Selectable(kKeys[i], key == i)) {
          key = i;
          changed = true;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::EndTable();
  }
  if (changed) {
    const auto validation = SpriteInteractionHandler::ValidateSpriteProperties(
        static_cast<uint8_t>(id), x, y, subtype, layer, key);
    const bool invalid_carrier = id != 0xE4 && (subtype & 7) == 7 && key != 0;
    ImGui::GetStateStorage()->SetInt(
        error_id, validation.ok() ? 0 : (invalid_carrier ? 2 : 1));
    if (validation.ok()) {
      // Job-changing ID/subtype edits in tagged projects are held for the
      // inline confirmation below; everything else applies immediately.
      // `sprite`/`sprites` may dangle after this call; only locals are used.
      (void)viewer.object_interaction()
          .entity_coordinator()
          .sprite_handler()
          .EditSpriteGuarded(index, static_cast<uint8_t>(id), x, y, subtype,
                             layer, key);
      ImGui::GetStateStorage()->SetBool(ImGui::GetID("GuardEditNote"), false);
    } else {
      // An invalid follow-up must never leave the previous proposal armed.
      viewer.object_interaction()
          .entity_coordinator()
          .sprite_handler()
          .CancelGuardEdit();
    }
  }
  DrawGuardEditHold(viewer, index);
  if (const int error = ImGui::GetStateStorage()->GetInt(error_id)) {
    gui::StyleColorGuard err_color(
        ImGuiCol_Text, gui::ResolveSemanticColor(gui::SemanticColor::Error));
    if (error == 2) {
      ImGui::TextWrapped(
          "%s An overlord cannot carry a key. Keep the key "
          "on a regular sprite. No change was made.",
          ICON_MD_ERROR_OUTLINE);
    } else {
      ImGui::TextWrapped(
          "%s Those fields encode a reserved sprite-list marker. "
          "Change the position, subtype, or layer before trying again.",
          ICON_MD_ERROR_OUTLINE);
    }
  }
  gui::TextMutedWrapped("16-px tile grid · Drag in canvas to move.");
  if (ImGui::TreeNode("Details & Encoding##SpriteDetails")) {
    gui::DrawAlignedTabularReadout(nullptr, "Sprite ID",
                                   absl::StrFormat("0x%02X", id).c_str());
    gui::DrawAlignedTabularReadout(
        nullptr, "Pixel pos",
        absl::StrFormat("%d,%d px (%d,%d tile)", x * 16, y * 16, x, y).c_str());
    gui::DrawAlignedTabularReadout(
        nullptr, "Subtype",
        absl::StrFormat("0x%02X (%d)", subtype, subtype).c_str());
    ImGui::TreePop();
  }
  // Keep placement and deletion on the committed actor while an edit is held.
  const bool held = viewer.object_interaction()
                        .entity_coordinator()
                        .sprite_handler()
                        .guard_edit_hold()
                        .has_value();
  ImGui::BeginDisabled(held);
  (void)DrawEntityActionRow(
      [&]() {
        // Re-read the committed actor after any inspector mutation. A key
        // drop belongs to the original placement and isn't duplicated.
        const auto* live_room =
            viewer.rooms()
                ? viewer.rooms()->GetIfLoaded(viewer.current_room_id())
                : nullptr;
        if (!live_room)
          return;
        const auto& live = live_room->GetSprites();
        if (index < live.size()) {
          const auto& placed = live[index];
          viewer.object_interaction().SetSpritePlacementMode(
              true, placed.id(), placed.subtype(), placed.layer());
        }
      },
      [&]() {
        (void)viewer.object_interaction()
            .entity_coordinator()
            .DeleteSelectedEntity();
      });
  ImGui::EndDisabled();

  if (HasMinecartRideInspectorSelection(viewer)) {
    ImGui::Separator();
    DrawMinecartRideInspector(viewer);
  }
}

void DrawItem(DungeonCanvasViewer& viewer, size_t index,
              gui::InputScalarTargetIdentity identity) {
  const auto& items = (*viewer.rooms())[viewer.current_room_id()].GetPotItems();
  if (index >= items.size()) {
    return;
  }
  const auto item = items[index];
  auto type = item.item;
  int x = item.GetPixelX(), y = item.GetPixelY();
  const char* name = GetDungeonPotItemName(type);
  DrawEntityHeader(ICON_MD_INVENTORY_2, absl::StrFormat("Pot item #%zu", index),
                   absl::StrFormat("0x%02X", type), name);
  DrawCompactTabularReadout(
      ICON_MD_GRID_ON, "Pos",
      absl::StrFormat("%d,%d px (%d,%d tile)", x, y, x / 8, y / 8));
  DrawDungeonPotItemSaveNotice();
  bool changed = false;
  bool position_changed = false;
  if (BeginProperties()) {
    if (BeginChoice("Type", "ItemType",
                    absl::StrFormat("%s (0x%02X)", name, type).c_str())) {
      gui::ScopedTabularFont tabular_font;
      for (size_t i = 0; i < kPotItemNames.size(); ++i) {
        const auto label = absl::StrFormat("0x%02X  %s", i, kPotItemNames[i]);
        if (ImGui::Selectable(label.c_str(), type == i)) {
          type = static_cast<uint8_t>(i);
          changed = true;
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("ItemType/%zu", i));
      }
      ImGui::EndCombo();
    }
    position_changed |= IntegerProperty("X (px)", "ItemX", x, 504, 8, identity);
    position_changed |= IntegerProperty("Y (px)", "ItemY", y, 504, 8, identity);
    ImGui::EndTable();
  }
  if (position_changed) {
    viewer.object_interaction().entity_coordinator().item_handler().UpdateItem(
        index, type, x, y);
  } else if (changed) {
    viewer.object_interaction()
        .entity_coordinator()
        .item_handler()
        .MutateItemType(index, type);
  }
  gui::TextMutedWrapped(
      "8-px snap grid · Layer and control flags are preserved.");
  if (ImGui::TreeNode("Details & Encoding##ItemDetails")) {
    gui::DrawAlignedTabularReadout(nullptr, "Item ID",
                                   absl::StrFormat("0x%02X", type).c_str());
    gui::DrawAlignedTabularReadout(
        nullptr, "Tile pos",
        absl::StrFormat("%d,%d tile (%d,%d px)", x / 8, y / 8, x, y).c_str());
    ImGui::TreePop();
  }
  (void)DrawEntityActionRow(
      [&]() { viewer.object_interaction().SetItemPlacementMode(true, type); },
      [&]() {
        (void)viewer.object_interaction()
            .entity_coordinator()
            .DeleteSelectedEntity();
      });
}

}  // namespace

const char* GetDungeonPotItemName(uint8_t item_id) {
  return item_id < kPotItemNames.size() ? kPotItemNames[item_id] : "Unknown";
}

void DrawDungeonPotItemSaveNotice() {
  if (core::FeatureFlags::get().dungeon.kSavePotItems) {
    return;
  }
  gui::StyleColorGuard notice_color(
      ImGuiCol_Text, gui::ResolveSemanticColor(gui::SemanticColor::Warning));
  ImGui::TextWrapped(
      "%s Pot-item saving is off. Enable Save Pot Items in File > Save Scope > "
      "Dungeon before saving.",
      ICON_MD_WARNING_AMBER);
}

void DrawDungeonEntityInspector(
    DungeonCanvasViewer& viewer,
    const std::function<void(int, size_t)>& jump_to_reciprocal) {
  if (!viewer.rooms() || viewer.current_room_id() < 0 ||
      viewer.current_room_id() >= static_cast<int>(viewer.rooms()->size())) {
    return;
  }
  const auto* context =
      viewer.object_interaction().entity_coordinator().tile_handler().context();
  // Connected-room navigation can display a new room before the editing
  // context moves to it. Never show fields from one room and write another.
  if (!context || context->current_room_id != viewer.current_room_id()) {
    ImGui::TextWrapped(
        "Open this room in the room canvas to edit its entities.");
    return;
  }
  const auto selection = BuildDungeonSelectionSnapshot(
      viewer.object_interaction(), viewer.rooms(), viewer.current_room_id());
  if (selection.HasMixedSelection()) {
    ImGui::TextWrapped("%s. Select one entity to edit its properties.",
                       GetDungeonSelectionSummaryText(selection).c_str());
    return;
  }
  const auto entity = selection.entity;
  gui::AutoWidgetScope scope("Dungeon/EntityInspector");
  gui::IdScope inspector_id("DungeonEntityInspector");
  gui::IdScope room_id_scope(viewer.current_room_id());
  gui::IdScope index_scope(static_cast<int>(entity.index));
  const gui::InputScalarTargetIdentity identity{
      reinterpret_cast<uintptr_t>(&viewer),
      static_cast<uint64_t>(viewer.current_room_id()), entity.index,
      static_cast<uint64_t>(entity.type)};
  switch (entity.type) {
    case EntityType::Door:
      DrawDoor(viewer, entity.index, jump_to_reciprocal);
      break;
    case EntityType::Sprite: {
      gui::DisabledScope disabled(viewer.header_read_only() ||
                                  !viewer.IsObjectInteractionEnabled());
      DrawSprite(viewer, entity.index, identity);
      break;
    }
    case EntityType::Item: {
      gui::DisabledScope disabled(viewer.header_read_only() ||
                                  !viewer.IsObjectInteractionEnabled());
      DrawItem(viewer, entity.index, identity);
      break;
    }
    default:
      break;
  }
}

}  // namespace yaze::editor
