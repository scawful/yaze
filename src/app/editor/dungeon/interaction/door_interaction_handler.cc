// Related header
#include "door_interaction_handler.h"
#include "util/i18n/tr.h"

// Third-party library headers
#include "imgui/imgui.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

// Project headers
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_connection_edit.h"
#include "app/editor/dungeon/interaction/ghost_preview_feedback.h"
#include "app/gui/core/theme_manager.h"
#include "zelda3/dungeon/dungeon_limits.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::editor {

namespace {

PlacementCapacityState ToPlacementCapacityState(
    DoorInteractionHandler::GhostCapacityState state) {
  return static_cast<PlacementCapacityState>(state);
}

ImVec2 EstimateBadgeTextSize(const std::string& label) {
  // Overlay hit-testing can run from headless interaction tests before ImGui has
  // baked a font atlas. Keep the clickable region independent of font state.
  return ImVec2(std::max(1.0f, static_cast<float>(label.size()) * 7.0f), 14.0f);
}

// A legacy conflict can be removed or left alone while editing another door.
// Reject only changes that introduce a conflicting occupant at a slot.
absl::Status CheckChangedSlots(const std::vector<zelda3::Room::Door>& before,
                               const std::vector<zelda3::Room::Door>& after) {
  auto by_slot = [](const std::vector<zelda3::Room::Door>& doors) {
    std::map<std::pair<zelda3::DoorDirection, int>,
             std::vector<zelda3::DoorType>>
        groups;
    for (const auto& door : doors)
      groups[{door.direction, door.position}].push_back(door.type);
    for (auto& [slot, types] : groups)
      std::sort(types.begin(), types.end());
    return groups;
  };
  const auto previous = by_slot(before);
  for (const auto& [slot, types] : by_slot(after)) {
    if (types.size() == 1 ||
        (types.size() == 2 && zelda3::CanShareDoorSlot(types[0], types[1])))
      continue;
    const auto old = previous.find(slot);
    if (old != previous.end() &&
        std::includes(old->second.begin(), old->second.end(), types.begin(),
                      types.end()))
      continue;
    return absl::FailedPreconditionError(
        absl::StrFormat("Door slot already used: %s pos=%d",
                        zelda3::GetDoorDirectionName(slot.first), slot.second));
  }
  return absl::OkStatus();
}

}  // namespace

std::string ExpandedDoorDisplayName(const zelda3::ExpandedDoorDef& def) {
  if (!def.display_name.empty()) {
    return def.display_name;
  }
  if (!def.slug.empty()) {
    return def.slug;
  }
  return absl::StrFormat("Expanded door 0x%02X", def.door_type);
}

std::string DoorTypeDisplayName(zelda3::DoorType type,
                                const zelda3::ExpandedEntityCatalog* catalog) {
  if (zelda3::IsExpandedDoorType(type)) {
    const auto* def = catalog != nullptr
                          ? catalog->FindDoor(static_cast<uint8_t>(type))
                          : nullptr;
    return def != nullptr
               ? ExpandedDoorDisplayName(*def)
               : absl::StrFormat("Expanded door 0x%02X",
                                 static_cast<int>(static_cast<uint8_t>(type)));
  }
  return std::string(zelda3::GetDoorTypeName(type));
}

std::string ExpandedDoorBaseBehaviorLabel(const zelda3::ExpandedDoorDef& def) {
  return absl::StrFormat(
      "%s (0x%02X)", zelda3::GetDoorTypeName(def.base_behavior),
      static_cast<int>(static_cast<uint8_t>(def.base_behavior)));
}

std::string FormatExpandedDoorComposition(const zelda3::ExpandedDoorDef& def) {
  if (!def.composition.has_value()) {
    return {};
  }
  return absl::StrFormat("%dx%d Tile8", def.composition->width_tiles,
                         def.composition->height_tiles);
}

std::string FormatExpandedDoorFaces(const zelda3::ExpandedDoorDef& def) {
  if (!def.composition.has_value() ||
      def.composition->supported_faces.empty()) {
    return "Any face";
  }
  std::string faces;
  for (const zelda3::DoorDirection face : def.composition->supported_faces) {
    if (!faces.empty()) {
      faces += ' ';
    }
    faces += zelda3::GetDoorDirectionName(face).substr(0, 1);
  }
  return faces;
}

DoorGhostFootprint ResolveDoorGhostFootprint(
    uint8_t position, zelda3::DoorDirection direction, zelda3::DoorType type,
    const zelda3::ExpandedEntityCatalog* catalog) {
  const auto [vanilla_x, vanilla_y, vanilla_w, vanilla_h] =
      zelda3::DoorPositionManager::GetDoorEditorBounds(position, direction,
                                                       type);
  DoorGhostFootprint footprint{vanilla_x, vanilla_y,    vanilla_w,
                               vanilla_h, std::nullopt, false};
  if (catalog == nullptr || !zelda3::IsExpandedDoorType(type)) {
    return footprint;
  }
  const auto* def = catalog->FindDoor(static_cast<uint8_t>(type));
  if (def == nullptr || !def->composition.has_value()) {
    return footprint;
  }
  const auto& comp = *def->composition;
  if (comp.width_tiles <= 0 || comp.height_tiles <= 0 ||
      !comp.SupportsFace(direction)) {
    return footprint;
  }

  const auto is_horizontal_face = [](zelda3::DoorDirection face) {
    return face == zelda3::DoorDirection::North ||
           face == zelda3::DoorDirection::South;
  };
  // `size_tiles` is authored for the first supported face's wall axis.
  const bool transpose = is_horizontal_face(comp.supported_faces.front()) !=
                         is_horizontal_face(direction);
  const int tile = zelda3::DoorPositionManager::kTileSize;
  // Plain ints, not a structured binding: Clang before 16 cannot capture a
  // binding in the lambda below (the MSan job's toolchain).
  const auto anchor =
      zelda3::DoorPositionManager::PositionToTileCoords(position, direction);
  const int anchor_x = anchor.first;
  const int anchor_y = anchor.second;

  const auto place = [&](int ox, int oy, int w, int h) {
    if (transpose) {
      std::swap(ox, oy);
      std::swap(w, h);
    }
    return zelda3::ExpandedTileRect{(anchor_x + ox) * tile,
                                    (anchor_y + oy) * tile, w * tile, h * tile};
  };

  const auto body =
      place(comp.origin_x, comp.origin_y, comp.width_tiles, comp.height_tiles);
  footprint.x = body.x;
  footprint.y = body.y;
  footprint.width = body.width;
  footprint.height = body.height;
  footprint.from_composition = true;
  if (comp.inset_redraw_rect.has_value()) {
    const auto& inset = *comp.inset_redraw_rect;
    footprint.inset = place(inset.x, inset.y, inset.width, inset.height);
  }
  return footprint;
}

bool IsEditableDoorTypeByte(uint8_t raw_type,
                            const zelda3::ExpandedEntityCatalog* catalog) {
  if (zelda3::IsExpandedDoorType(raw_type)) {
    return catalog != nullptr && catalog->FindDoor(raw_type) != nullptr;
  }
  return (raw_type & 1) == 0 && raw_type <= 0x66;
}

absl::Status DoorInteractionHandler::ValidateDoorTypeForFace(
    zelda3::DoorType type, zelda3::DoorDirection direction) const {
  if (!zelda3::IsExpandedDoorType(type)) {
    return absl::OkStatus();
  }
  const auto* catalog = expanded_catalog();
  const auto raw_type = static_cast<uint8_t>(type);
  if (catalog == nullptr || catalog->FindDoor(raw_type) == nullptr) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded door 0x%02X is not in the loaded OOSD table", raw_type));
  }
  return catalog->ValidateDoorFace(raw_type, direction);
}

void DoorInteractionHandler::BeginPlacement() {
  placement_layout_.reset();
  door_placement_mode_ = true;
  ClearSelection();
}

void DoorInteractionHandler::CancelPlacement() {
  door_placement_mode_ = false;
  detected_door_direction_ = zelda3::DoorDirection::North;
  snapped_door_position_ = 0;
}

bool DoorInteractionHandler::HandleClick(int canvas_x, int canvas_y) {
  if (!HasValidContext())
    return false;

  if (door_placement_mode_) {
    if (IsWithinBounds(canvas_x, canvas_y)) {
      PlaceDoorAtSnappedPosition(canvas_x, canvas_y);
    }
    return true;
  }

  // Try to select door at position
  auto door_index = GetEntityAtPosition(canvas_x, canvas_y);
  if (door_index.has_value()) {
    const auto* room = ctx_->GetCurrentRoomConst();
    if (!room || *door_index >= room->GetDoors().size()) {
      return false;
    }
    const auto [anchor_x, anchor_y] =
        room->GetDoors()[*door_index].GetPixelCoords();

    SelectDoor(*door_index);
    is_dragging_ = true;
    drag_start_pos_ =
        ImVec2(static_cast<float>(canvas_x), static_cast<float>(canvas_y));
    drag_current_pos_ = drag_start_pos_;
    drag_grab_offset_from_anchor_ =
        ImVec2(static_cast<float>(canvas_x - anchor_x),
               static_cast<float>(canvas_y - anchor_y));
    return true;
  }

  ClearSelection();
  return false;
}

void DoorInteractionHandler::HandleDrag(ImVec2 current_pos, ImVec2 delta) {
  if (!is_dragging_ || !selected_door_index_.has_value())
    return;

  drag_current_pos_ = current_pos;
}

void DoorInteractionHandler::HandleRelease() {
  mutation_status_ = absl::OkStatus();
  if (!is_dragging_ || !selected_door_index_.has_value()) {
    is_dragging_ = false;
    return;
  }

  auto* room = GetCurrentRoom();
  if (!room) {
    is_dragging_ = false;
    return;
  }

  if (*selected_door_index_ >= room->GetDoors().size()) {
    is_dragging_ = false;
    return;
  }

  // HandleClick primes drag state so a selected door can move immediately, but
  // a plain click must not canonicalize distinct ROM positions that share the
  // same visual snap slot.
  if (drag_current_pos_.x == drag_start_pos_.x &&
      drag_current_pos_.y == drag_start_pos_.y) {
    is_dragging_ = false;
    return;
  }

  const auto [drag_x, drag_y] = GetCurrentDragAnchorPosition();

  // Detect wall from final position
  zelda3::DoorDirection direction;
  if (zelda3::DoorPositionManager::DetectWallFromPosition(drag_x, drag_y,
                                                          direction)) {
    uint8_t position = zelda3::DoorPositionManager::SnapToNearestPosition(
        drag_x, drag_y, direction);

    if (zelda3::DoorPositionManager::IsValidPosition(position, direction)) {
      auto candidate = room->GetDoors();
      auto& door = candidate[*selected_door_index_];
      if (door.position != position || door.direction != direction) {
        const absl::Status face_status =
            ValidateDoorTypeForFace(door.type, direction);
        if (!face_status.ok()) {
          mutation_status_ = face_status;
          if (mutation_error_callback_) {
            mutation_error_callback_(mutation_status_);
          }
          is_dragging_ = false;
          return;
        }
        door.position = position;
        door.direction = direction;

        // Re-encode bytes for ROM storage
        auto [b1, b2] = door.EncodeBytes();
        door.byte1 = b1;
        door.byte2 = b2;

        if (!PreflightDoors(candidate)) {
          is_dragging_ = false;
          return;
        }
        room = GetCurrentRoom();
        ctx_->NotifyMutation(MutationDomain::kDoors);
        room->GetDoors() = std::move(candidate);
        room->MarkObjectStreamDirty();
        ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
      }
    }
  }

  is_dragging_ = false;
}

bool DoorInteractionHandler::HandleOverlayClick(int canvas_x, int canvas_y) {
  if (!selected_door_index_.has_value() || !HasValidContext() || is_dragging_) {
    return false;
  }

  auto* room = GetCurrentRoom();
  if (!room) {
    return false;
  }

  const auto& doors = room->GetDoors();
  if (*selected_door_index_ >= doors.size()) {
    return false;
  }

  const auto& door = doors[*selected_door_index_];
  const DoorGhostFootprint bounds = ResolveDoorGhostFootprint(
      door.position, door.direction, door.type, expanded_catalog());
  const DungeonCanvasTransform transform = GetCanvasTransform();
  const float scale = transform.scale();
  const ImVec2 door_pos = transform.RoomPixelsToScreen(
      ImVec2(static_cast<float>(bounds.x), static_cast<float>(bounds.y)));
  const ImVec2 door_size = transform.RoomSizeToScreen(ImVec2(
      static_cast<float>(bounds.width), static_cast<float>(bounds.height)));
  const auto badge = BuildPairBadgeOverlay(door, door_pos, door_size, scale);
  if (!badge.has_value() || badge->target_room_id < 0) {
    return false;
  }

  const ImVec2 screen_pos = transform.RoomPixelsToScreen(
      ImVec2(static_cast<float>(canvas_x), static_cast<float>(canvas_y)));
  const ImVec2 badge_max(badge->screen_pos.x + badge->screen_size.x,
                         badge->screen_pos.y + badge->screen_size.y);
  if (screen_pos.x < badge->screen_pos.x ||
      screen_pos.y < badge->screen_pos.y || screen_pos.x > badge_max.x ||
      screen_pos.y > badge_max.y) {
    return false;
  }

  NavigateToPairBadge(*badge);
  return true;
}

DoorInteractionHandler::GhostCapacityState
DoorInteractionHandler::GetPlacementGhostCapacityState() const {
  auto* room = GetCurrentRoom();
  const size_t current_door_count = room ? room->GetDoors().size() : 0;
  return static_cast<GhostCapacityState>(
      GetPlacementCapacityState(current_door_count, zelda3::kMaxDoors));
}

void DoorInteractionHandler::DrawGhostPreview() {
  if (!door_placement_mode_ || !HasValidContext())
    return;

  const auto pointer_screen_pos = GetPointerScreenPosition();
  if (!pointer_screen_pos.has_value())
    return;

  const DungeonCanvasTransform transform = GetCanvasTransform();
  const auto [canvas_x, canvas_y] =
      transform.ScreenToRoomPixelCoordinates(*pointer_screen_pos);

  // Try to update snapped position
  if (!UpdateSnappedPosition(canvas_x, canvas_y)) {
    // Placement guidance: make invalid hover state explicit instead of showing
    // no preview.
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 hint_pos(pointer_screen_pos->x + 14.0f,
                    pointer_screen_pos->y + 10.0f);
    draw_list->AddText(hint_pos, ImGui::GetColorU32(theme.agent.status_warning),
                       "Move cursor near a wall to place door");
    ImGui::SetTooltip(tr("Door placement requires a wall-adjacent position."));
    return;  // Not near a wall
  }

  const DoorGhostFootprint footprint = ResolveDoorGhostFootprint(
      snapped_door_position_, detected_door_direction_, preview_door_type_,
      expanded_catalog());
  const int snap_canvas_x = footprint.x;
  const int snap_canvas_y = footprint.y;
  const int door_width_px = footprint.width;
  const int door_height_px = footprint.height;

  // Draw ghost preview
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const float scale = transform.scale();
  const ImVec2 preview_start = transform.RoomPixelsToScreen(ImVec2(
      static_cast<float>(snap_canvas_x), static_cast<float>(snap_canvas_y)));
  const ImVec2 preview_size = transform.RoomSizeToScreen(ImVec2(
      static_cast<float>(door_width_px), static_cast<float>(door_height_px)));
  const ImVec2 preview_end(preview_start.x + preview_size.x,
                           preview_start.y + preview_size.y);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  const auto capacity_state = GetPlacementGhostCapacityState();
  const auto placement_state = ToPlacementCapacityState(capacity_state);
  auto* room = GetCurrentRoom();
  const size_t current_door_count = room ? room->GetDoors().size() : 0;

  const bool face_supported =
      ValidateDoorTypeForFace(preview_door_type_, detected_door_direction_)
          .ok();
  absl::Status slot_status;
  absl::Status layout_status;
  if (room) {
    slot_status = zelda3::CheckDoorSlotOccupancy(
        *room, detected_door_direction_, snapped_door_position_,
        preview_door_type_);
    if (auto* rom = room->rom(); rom != nullptr && rom->is_loaded()) {
      if (!placement_layout_ || layout_rom_ != rom ||
          preview_layout_id_ != room->layout_id() ||
          layout_revision_ != rom->object_tile_revision()) {
        placement_layout_ =
            zelda3::ReadFixedLayoutShape(*rom, room->layout_id());
        layout_rom_ = rom;
        layout_revision_ = rom->object_tile_revision();
        preview_layout_id_ = room->layout_id();
      }
      layout_status = placement_layout_->status();
      const bool marker =
          preview_door_type_ == zelda3::DoorType::ExitMarker ||
          preview_door_type_ == zelda3::DoorType::DungeonSwapMarker ||
          preview_door_type_ == zelda3::DoorType::LayerSwapMarker;
      if (layout_status.ok() && !marker)
        layout_status = (**placement_layout_)
                            .Check(room->id(),
                                   {footprint.x / 8, footprint.y / 8,
                                    footprint.width / 8, footprint.height / 8},
                                   true);
    }
  }
  ImVec4 base_color = GetPlacementAccentColor(theme, placement_state,
                                              theme.dungeon.selection_primary);
  if (!face_supported || !slot_status.ok())
    base_color = static_cast<ImVec4>(theme.agent.status_error);
  else if (!layout_status.ok())
    base_color = static_cast<ImVec4>(theme.agent.status_warning);

  // Draw semi-transparent filled rectangle
  ImVec4 fill_vec(base_color.x, base_color.y, base_color.z, 0.31f);
  draw_list->AddRectFilled(preview_start, preview_end,
                           ImGui::GetColorU32(fill_vec));

  // Draw outline
  ImVec4 outline_color(base_color.x, base_color.y, base_color.z, 0.9f);
  draw_list->AddRect(preview_start, preview_end,
                     ImGui::GetColorU32(outline_color), 0.0f, 2.0f);

  if (footprint.inset.has_value()) {
    const ImVec2 inset_start = transform.RoomPixelsToScreen(
        ImVec2(static_cast<float>(footprint.inset->x),
               static_cast<float>(footprint.inset->y)));
    const ImVec2 inset_size = transform.RoomSizeToScreen(
        ImVec2(static_cast<float>(footprint.inset->width),
               static_cast<float>(footprint.inset->height)));
    const ImVec4 inset_color(base_color.x, base_color.y, base_color.z, 0.6f);
    draw_list->AddRect(
        inset_start,
        ImVec2(inset_start.x + inset_size.x, inset_start.y + inset_size.y),
        ImGui::GetColorU32(inset_color), 0.0f, 1.0f);
  }

  // Draw door type label
  std::string type_name =
      DoorTypeDisplayName(preview_door_type_, expanded_catalog());
  std::string dir_name(zelda3::GetDoorDirectionName(detected_door_direction_));
  std::string label = type_name + " (" + dir_name + ")";
  if (!face_supported) {
    label += " - unsupported face";
  } else if (!slot_status.ok()) {
    label += " - occupied slot";
  } else if (!layout_status.ok()) {
    label += absl::IsFailedPrecondition(layout_status)
                 ? " - fixed layout conflict"
                 : " - layout unverified";
  }

  ImVec2 text_pos(preview_start.x, preview_start.y - 16 * scale);
  draw_list->AddText(text_pos,
                     ImGui::GetColorU32(static_cast<ImVec4>(
                         theme.text_primary.WithAlpha(200.0f / 255.0f))),
                     label.c_str());

  const std::string badge_text =
      absl::StrFormat("Doors %zu/%zu", current_door_count, zelda3::kMaxDoors);
  ImVec2 badge_min;
  switch (detected_door_direction_) {
    case zelda3::DoorDirection::North:
      badge_min = ImVec2(preview_start.x, preview_end.y + 6.0f);
      break;
    case zelda3::DoorDirection::South: {
      const ImVec2 badge_size = ImGui::CalcTextSize(badge_text.c_str());
      const ImVec2 status_size = ImGui::CalcTextSize(
          GetPlacementCapacityStatusText(placement_state).data());
      const float badge_height = badge_size.y + status_size.y + 14.0f;
      badge_min =
          ImVec2(preview_start.x, preview_start.y - badge_height - 6.0f);
      break;
    }
    case zelda3::DoorDirection::West:
      badge_min = ImVec2(preview_end.x + 6.0f, preview_start.y);
      break;
    case zelda3::DoorDirection::East: {
      const ImVec2 badge_size = ImGui::CalcTextSize(badge_text.c_str());
      const ImVec2 status_size = ImGui::CalcTextSize(
          GetPlacementCapacityStatusText(placement_state).data());
      const float badge_width = std::max(badge_size.x, status_size.x) + 14.0f;
      badge_min = ImVec2(preview_start.x - badge_width - 6.0f, preview_start.y);
      break;
    }
  }
  DrawPlacementCapacityBadge(draw_list, badge_min, theme, placement_state,
                             badge_text);

  if ((!slot_status.ok() || !layout_status.ok()) &&
      ImGui::IsMouseHoveringRect(preview_start, preview_end)) {
    const auto& status = !slot_status.ok() ? slot_status : layout_status;
    ImGui::SetTooltip("%s", std::string(status.message()).c_str());
    return;
  }
  // Capacity tooltip when at/near limit
  if (capacity_state != GhostCapacityState::kNormal &&
      ImGui::IsMouseHoveringRect(preview_start, preview_end)) {
    ImGui::SetTooltip(
        tr("Doors: %zu/%zu\n%s"), current_door_count, zelda3::kMaxDoors,
        GetPlacementCapacityTooltipSuffix(placement_state).data());
  }
}

void DoorInteractionHandler::DrawSelectionHighlight() {
  if (!selected_door_index_.has_value() || !HasValidContext())
    return;

  auto* room = GetCurrentRoom();
  if (!room)
    return;

  const auto& doors = room->GetDoors();
  if (*selected_door_index_ >= doors.size())
    return;

  const auto& door = doors[*selected_door_index_];
  DoorGhostFootprint bounds = ResolveDoorGhostFootprint(
      door.position, door.direction, door.type, expanded_catalog());

  // If dragging, use current drag position for door preview
  if (is_dragging_) {
    const auto [drag_x, drag_y] = GetCurrentDragAnchorPosition();

    zelda3::DoorDirection dir;
    bool is_inner = false;
    if (zelda3::DoorPositionManager::DetectWallSection(drag_x, drag_y, dir,
                                                       is_inner)) {
      uint8_t snap_pos = zelda3::DoorPositionManager::SnapToNearestPosition(
          drag_x, drag_y, dir);
      bounds = ResolveDoorGhostFootprint(snap_pos, dir, door.type,
                                         expanded_catalog());
    }
  }
  const int door_x = bounds.x;
  const int door_y = bounds.y;
  const int door_w = bounds.width;
  const int door_h = bounds.height;

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const DungeonCanvasTransform transform = GetCanvasTransform();
  const float scale = transform.scale();
  const ImVec2 pos = transform.RoomPixelsToScreen(
      ImVec2(static_cast<float>(door_x), static_cast<float>(door_y)));
  const ImVec2 size = transform.RoomSizeToScreen(
      ImVec2(static_cast<float>(door_w), static_cast<float>(door_h)));

  const auto& ui_theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 color = ImGui::GetColorU32(
      static_cast<ImVec4>(ui_theme.warning.WithAlpha(180.0f / 255.0f)));
  const ImU32 fill_color = ImGui::GetColorU32(
      static_cast<ImVec4>(ui_theme.warning.WithAlpha(0.10f)));

  draw_list->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                           fill_color);
  draw_list->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), color, 0.0f,
                     2.0f);

  ImVec2 label_pos(pos.x, pos.y - 14 * scale);
  draw_list->AddText(
      label_pos,
      ImGui::GetColorU32(static_cast<ImVec4>(
          ui_theme.text_primary.WithAlpha(220.0f / 255.0f))),
      zelda3::IsExpandedDoorType(door.type)
          ? DoorTypeDisplayName(door.type, expanded_catalog()).c_str()
          : "Door");

  if (auto badge = BuildPairBadgeOverlay(door, pos, size, scale)) {
    const ImVec2 badge_max(badge->screen_pos.x + badge->screen_size.x,
                           badge->screen_pos.y + badge->screen_size.y);
    const bool interactive =
        badge->target_room_id >= 0 && ctx_ && ctx_->on_door_pair_navigation;
    const bool hovered =
        interactive && ImGui::IsMouseHoveringRect(badge->screen_pos, badge_max);

    draw_list->AddText(badge->screen_pos, badge->color, badge->label.c_str());
    if (hovered) {
      const ImU32 hover_color = ImGui::GetColorU32(ui_theme.agent.accent);
      draw_list->AddLineH(badge->screen_pos.x, badge_max.x, badge_max.y + 1.0f,
                          hover_color);
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::SetTooltip(tr("Open room 0x%03X"), badge->target_room_id);
    }
  }

  // Draw snap indicators when dragging
  if (is_dragging_) {
    DrawSnapIndicators();
  }
}

std::optional<DoorInteractionHandler::PairBadgeOverlay>
DoorInteractionHandler::BuildPairBadgeOverlay(const zelda3::Room::Door& door,
                                              ImVec2 door_pos, ImVec2 door_size,
                                              float scale) const {
  if (is_dragging_ || !ctx_ || !ctx_->rooms)
    return std::nullopt;
  const auto* current = ctx_->rooms->GetIfMaterialized(ctx_->current_room_id);
  if (!current || !zelda3::IsRoomConnectionDoor(door, current->GetDoors())) {
    return std::nullopt;
  }

  const auto& ui_theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 neutral_badge = ImGui::ColorConvertFloat4ToU32(
      static_cast<ImVec4>(ui_theme.text_secondary.WithAlpha(220.0f / 255.0f)));
  const ImU32 warning_badge = ImGui::ColorConvertFloat4ToU32(
      static_cast<ImVec4>(ui_theme.warning.WithAlpha(235.0f / 255.0f)));
  const ImU32 error_badge = ImGui::ColorConvertFloat4ToU32(
      static_cast<ImVec4>(ui_theme.error.WithAlpha(235.0f / 255.0f)));
  const ImU32 success_badge = ImGui::ColorConvertFloat4ToU32(
      static_cast<ImVec4>(ui_theme.success.WithAlpha(235.0f / 255.0f)));

  PairBadgeOverlay badge;
  const bool ordinary = door.type == zelda3::DoorType::NormalDoor ||
                        door.type == zelda3::DoorType::NormalDoorLower;
  const int room_count = static_cast<int>(ctx_->rooms->size());
  const auto redirect = zelda3::ResolveCardinalDoor(
      *current, static_cast<int>(door.direction), door.position);
  if (redirect && redirect->destination != redirect->vanilla_destination) {
    // Inspect the actual room without loading it during a draw or offering
    // to create a matching door in the unrelated grid neighbor.
    if (!zelda3::IsDungeonRoomId(redirect->destination, room_count))
      return std::nullopt;
    badge.target_room_id = redirect->destination;
    const auto position =
        door.position < 6 ? door.position + 6 : door.position - 6;
    std::tie(badge.target_tile_x, badge.target_tile_y) =
        zelda3::DoorPositionManager::PositionToTileCoords(
            position, OppositeDir(door.direction));
    badge.label = absl::StrFormat("inspect 0x%03X", badge.target_room_id);
    badge.color = neutral_badge;
  } else if (ordinary) {
    const auto target =
        DungeonConnectionTargetRoom(ctx_->current_room_id, door, room_count);
    if (!target.ok()) {
      return std::nullopt;
    }
    const int neighbor = *target;
    badge.target_room_id = neighbor;
    const auto opposite = OppositeDir(door.direction);
    const uint8_t return_position =
        door.position < 6 ? door.position + 6 : door.position - 6;
    std::tie(badge.target_tile_x, badge.target_tile_y) =
        zelda3::DoorPositionManager::PositionToTileCoords(return_position,
                                                          opposite);
    // Drawing and hit-testing must not decode unopened rooms. The inspector
    // loads target data explicitly when it builds an editable preview.
    const auto* source_room = ctx_->rooms->GetIfLoaded(ctx_->current_room_id);
    const auto* target_room = ctx_->rooms->GetIfLoaded(neighbor);
    if (!source_room || !target_room || !source_room->AreObjectsLoaded() ||
        !target_room->AreObjectsLoaded() || !selected_door_index_) {
      badge.label = absl::StrFormat("inspect 0x%03X", neighbor);
      badge.color = neutral_badge;
    } else {
      const auto layer = door.type == zelda3::DoorType::NormalDoorLower
                             ? DungeonConnectionLayer::kLower
                             : DungeonConnectionLayer::kUpper;
      const auto plan = PlanDungeonDoorConnection(
          *source_room, *target_room,
          {ctx_->current_room_id, *selected_door_index_, layer});
      if (!plan.ok()) {
        badge.label = absl::StrFormat("blocked 0x%03X", neighbor);
        badge.color = warning_badge;
      } else if (plan->creates_return) {
        badge.label = absl::StrFormat("no pair 0x%03X", neighbor);
        badge.color = error_badge;
      } else {
        badge.target_door_index = plan->target_door_index;
        if (plan->changed()) {
          badge.label = absl::StrFormat("layer mismatch 0x%03X", neighbor);
          badge.color = warning_badge;
        } else {
          badge.label = absl::StrFormat("pair 0x%03X", neighbor);
          badge.color = success_badge;
        }
      }
    }
  } else if (const int neighbor = NeighborRoomId(
                 ctx_->current_room_id, door.direction,
                 ctx_->rooms ? static_cast<int>(ctx_->rooms->size())
                             : zelda3::kNumberOfRooms);
             neighbor < 0) {
    badge.label = "edge";
    badge.color = neutral_badge;
  } else {
    badge.target_room_id = neighbor;
    const auto opposite = OppositeDir(door.direction);
    const auto& neighbor_doors = (*ctx_->rooms)[neighbor].GetDoors();
    bool any_on_opposite = false;
    for (size_t i = 0; i < neighbor_doors.size(); ++i) {
      const auto& nd = neighbor_doors[i];
      if (nd.direction != opposite ||
          !zelda3::IsRoomConnectionDoor(nd, neighbor_doors)) {
        continue;
      }

      any_on_opposite = true;
      if (!badge.target_door_index.has_value()) {
        badge.target_door_index = i;
      }
      if (nd.position == door.position) {
        badge.target_door_index = i;
        break;
      }
    }

    if (badge.target_door_index.has_value()) {
      const auto& target_door = neighbor_doors[*badge.target_door_index];
      const auto [target_tile_x, target_tile_y] = target_door.GetTileCoords();
      badge.target_tile_x = target_tile_x;
      badge.target_tile_y = target_tile_y;
    } else {
      const auto [target_tile_x, target_tile_y] =
          zelda3::DoorPositionManager::PositionToTileCoords(door.position,
                                                            opposite);
      badge.target_tile_x = target_tile_x;
      badge.target_tile_y = target_tile_y;
    }

    if (badge.target_door_index.has_value() &&
        neighbor_doors[*badge.target_door_index].position == door.position) {
      badge.label = absl::StrFormat("nearby 0x%03X", neighbor);
      badge.color = warning_badge;  // Unverified special door
    } else if (any_on_opposite) {
      badge.label = absl::StrFormat("~0x%03X", neighbor);
      badge.color = warning_badge;  // amber
    } else {
      badge.label = absl::StrFormat("no pair 0x%03X", neighbor);
      badge.color = error_badge;  // red-orange
    }
  }

  switch (door.direction) {
    case zelda3::DoorDirection::North:
      badge.screen_pos = ImVec2(door_pos.x + 40.0f, door_pos.y - 14 * scale);
      break;
    case zelda3::DoorDirection::South:
      badge.screen_pos = ImVec2(door_pos.x, door_pos.y + door_size.y + 2.0f);
      break;
    case zelda3::DoorDirection::West:
      badge.screen_pos =
          ImVec2(door_pos.x - 88.0f, door_pos.y + door_size.y * 0.5f - 7.0f);
      break;
    case zelda3::DoorDirection::East:
      badge.screen_pos = ImVec2(door_pos.x + door_size.x + 6.0f,
                                door_pos.y + door_size.y * 0.5f - 7.0f);
      break;
  }
  badge.screen_size = EstimateBadgeTextSize(badge.label);
  return badge;
}

void DoorInteractionHandler::NavigateToPairBadge(
    const PairBadgeOverlay& badge) const {
  if (!ctx_ || !ctx_->on_door_pair_navigation || badge.target_room_id < 0) {
    return;
  }
  ctx_->on_door_pair_navigation(badge.target_room_id, badge.target_door_index,
                                badge.target_tile_x, badge.target_tile_y);
}

std::optional<size_t> DoorInteractionHandler::GetEntityAtPosition(
    int canvas_x, int canvas_y) const {
  if (!HasValidContext() || !IsWithinBounds(canvas_x, canvas_y))
    return std::nullopt;

  auto* room = ctx_->GetCurrentRoomConst();
  if (!room)
    return std::nullopt;

  const auto& doors = room->GetDoors();
  for (size_t i = 0; i < doors.size(); ++i) {
    const auto& door = doors[i];

    const DoorGhostFootprint bounds = ResolveDoorGhostFootprint(
        door.position, door.direction, door.type, expanded_catalog());

    if (canvas_x >= bounds.x && canvas_x < bounds.x + bounds.width &&
        canvas_y >= bounds.y && canvas_y < bounds.y + bounds.height) {
      return i;
    }
  }

  return std::nullopt;
}

void DoorInteractionHandler::SelectDoor(size_t index) {
  selected_door_index_ = index;
  ctx_->NotifyEntityChanged();
}

void DoorInteractionHandler::ClearSelection() {
  selected_door_index_ = std::nullopt;
  is_dragging_ = false;
}

bool DoorInteractionHandler::PreflightDoors(
    const std::vector<zelda3::Room::Door>& candidate) {
  mutation_status_ = absl::OkStatus();
  const auto* source_context = ctx_;
  const int room_id = ctx_->current_room_id;
  const auto* source_room = GetCurrentRoom();
  mutation_status_ = CheckChangedSlots(source_room->GetDoors(), candidate);
  if (mutation_status_.ok() && door_mutation_preflight_)
    mutation_status_ = door_mutation_preflight_(room_id, candidate);
  if (mutation_status_.ok() &&
      (ctx_ != source_context || !HasValidContext() ||
       ctx_->current_room_id != room_id || GetCurrentRoom() != source_room)) {
    mutation_status_ = absl::FailedPreconditionError(
        "Door room changed during edit preflight; repeat the edit");
  }
  if (!mutation_status_.ok() && mutation_error_callback_) {
    mutation_error_callback_(mutation_status_);
  }
  return mutation_status_.ok();
}

void DoorInteractionHandler::DeleteSelected() {
  mutation_status_ = absl::OkStatus();
  if (!selected_door_index_.has_value() || !HasValidContext())
    return;

  auto* room = GetCurrentRoom();
  if (!room)
    return;

  auto candidate = room->GetDoors();
  if (*selected_door_index_ >= candidate.size())
    return;

  candidate.erase(candidate.begin() +
                  static_cast<ptrdiff_t>(*selected_door_index_));
  if (!PreflightDoors(candidate)) {
    return;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);
  room->GetDoors() = std::move(candidate);
  room->MarkObjectStreamDirty();
  ClearSelection();
  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
  ctx_->NotifyEntityChanged();
}

void DoorInteractionHandler::DeleteAll() {
  mutation_status_ = absl::OkStatus();
  if (!HasValidContext()) {
    return;
  }

  auto* room = GetCurrentRoom();
  if (!room || room->GetDoors().empty()) {
    return;
  }

  if (!PreflightDoors({})) {
    return;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);
  room->GetDoors().clear();
  room->MarkObjectStreamDirty();
  ClearSelection();
  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
  ctx_->NotifyEntityChanged();
}

bool DoorInteractionHandler::NudgeSelected(int delta_x, int delta_y) {
  mutation_status_ = absl::OkStatus();
  if (!selected_door_index_.has_value() || !HasValidContext()) {
    return false;
  }

  auto* room = GetCurrentRoom();
  if (!room) {
    return false;
  }

  auto candidate = room->GetDoors();
  if (*selected_door_index_ >= candidate.size()) {
    return false;
  }

  auto& door = candidate[*selected_door_index_];
  int position_delta = 0;
  switch (door.direction) {
    case zelda3::DoorDirection::North:
    case zelda3::DoorDirection::South:
      position_delta = delta_x;
      break;
    case zelda3::DoorDirection::West:
    case zelda3::DoorDirection::East:
      position_delta = delta_y;
      break;
  }

  if (position_delta == 0) {
    return false;
  }

  const int next_position =
      std::clamp(static_cast<int>(door.position) + position_delta, 0,
                 zelda3::DoorPositionManager::kMaxDoorPositions - 1);
  if (next_position == door.position ||
      !zelda3::DoorPositionManager::IsValidPosition(
          static_cast<uint8_t>(next_position), door.direction)) {
    return false;
  }

  door.position = static_cast<uint8_t>(next_position);
  auto [b1, b2] = door.EncodeBytes();
  door.byte1 = b1;
  door.byte2 = b2;
  if (!PreflightDoors(candidate)) {
    return false;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);
  room->GetDoors() = std::move(candidate);
  room->MarkObjectStreamDirty();
  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
  ctx_->NotifyEntityChanged();
  return true;
}

bool DoorInteractionHandler::MutateDoorType(size_t index,
                                            zelda3::DoorType new_type) {
  mutation_status_ = absl::OkStatus();
  auto* room = GetCurrentRoom();
  if (!room || index >= room->GetDoors().size()) {
    return false;
  }
  const auto& door = room->GetDoors()[index];
  return UpdateDoor(index, new_type, door.direction, door.position);
}

bool DoorInteractionHandler::UpdateDoor(size_t index, zelda3::DoorType type,
                                        zelda3::DoorDirection direction,
                                        uint8_t position) {
  mutation_status_ = absl::OkStatus();
  if (!HasValidContext()) {
    return false;
  }
  const auto raw_type = static_cast<uint8_t>(type);
  if (!IsEditableDoorTypeByte(raw_type, expanded_catalog()) ||
      static_cast<unsigned>(direction) > 3 ||
      !zelda3::DoorPositionManager::IsValidPosition(position, direction)) {
    return false;
  }
  if (const absl::Status face_status = ValidateDoorTypeForFace(type, direction);
      !face_status.ok()) {
    mutation_status_ = face_status;
    if (mutation_error_callback_) {
      mutation_error_callback_(mutation_status_);
    }
    return false;
  }
  auto* room = GetCurrentRoom();
  if (!room || index >= room->GetDoors().size()) {
    return false;
  }
  auto candidate = room->GetDoors();
  auto& door = candidate[index];
  if (door.type == type && door.direction == direction &&
      door.position == position) {
    return false;
  }
  door.type = type;
  door.direction = direction;
  door.position = position;
  const auto [b1, b2] = door.EncodeBytes();
  door.byte1 = b1;
  door.byte2 = b2;
  if (!PreflightDoors(candidate)) {
    return false;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);
  room->GetDoors() = std::move(candidate);
  room->MarkObjectStreamDirty();
  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
  ctx_->NotifyEntityChanged();
  return true;
}

DoorInteractionHandler::DoorTypeBulkResult DoorInteractionHandler::SetDoorsType(
    const std::vector<size_t>& indices, zelda3::DoorType new_type) {
  mutation_status_ = absl::OkStatus();
  DoorTypeBulkResult result;
  const auto raw_type = static_cast<uint8_t>(new_type);
  if (!IsEditableDoorTypeByte(raw_type, expanded_catalog())) {
    result.status = absl::InvalidArgumentError(
        absl::StrFormat("Door type 0x%02X is not a valid door type", raw_type));
    mutation_status_ = result.status;
    if (mutation_error_callback_)
      mutation_error_callback_(mutation_status_);
    return result;
  }
  if (!HasValidContext()) {
    result.status = absl::FailedPreconditionError("No dungeon room is open");
    return result;
  }
  auto* room = GetCurrentRoom();
  if (!room) {
    result.status = absl::FailedPreconditionError("No dungeon room is open");
    return result;
  }
  auto candidate = room->GetDoors();
  std::vector<bool> seen(candidate.size(), false);
  for (const size_t index : indices) {
    if (index >= candidate.size() || seen[index])
      continue;
    seen[index] = true;
    auto& door = candidate[index];
    if (door.type == new_type) {
      ++result.unchanged;
      continue;
    }
    if (const absl::Status face_status =
            ValidateDoorTypeForFace(new_type, door.direction);
        !face_status.ok()) {
      result.status = face_status;
      mutation_status_ = face_status;
      if (mutation_error_callback_) {
        mutation_error_callback_(mutation_status_);
      }
      result.changed = 0;
      return result;
    }
    door.type = new_type;
    const auto [b1, b2] = door.EncodeBytes();
    door.byte1 = b1;
    door.byte2 = b2;
    ++result.changed;
  }
  if (result.changed == 0)
    return result;
  if (!PreflightDoors(candidate)) {
    result.status = mutation_status_;
    result.changed = 0;
    return result;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);
  room->GetDoors() = std::move(candidate);
  room->MarkObjectStreamDirty();
  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
  ctx_->NotifyEntityChanged();
  return result;
}

DoorInteractionHandler::DoorTypeBulkResult
DoorInteractionHandler::SetAllDoorsType(zelda3::DoorType new_type) {
  std::vector<size_t> indices;
  if (const auto* room = GetCurrentRoom(); room && HasValidContext()) {
    indices.resize(room->GetDoors().size());
    for (size_t i = 0; i < indices.size(); ++i)
      indices[i] = i;
  }
  return SetDoorsType(indices, new_type);
}

void DoorInteractionHandler::PlaceDoorAtSnappedPosition(int canvas_x,
                                                        int canvas_y) {
  mutation_status_ = absl::OkStatus();
  if (!HasValidContext()) {
    placement_block_reason_ = PlacementBlockReason::kInvalidRoom;
    return;
  }

  auto* room = GetCurrentRoom();
  if (!room) {
    placement_block_reason_ = PlacementBlockReason::kInvalidRoom;
    return;
  }

  // Enforce door limit at placement time (matches DungeonValidator::zelda3::kMaxDoors)

  if (room->GetDoors().size() >= zelda3::kMaxDoors) {
    placement_block_reason_ = PlacementBlockReason::kDoorLimit;
    return;
  }

  // Detect wall from position
  zelda3::DoorDirection direction;
  if (!zelda3::DoorPositionManager::DetectWallFromPosition(canvas_x, canvas_y,
                                                           direction)) {
    placement_block_reason_ = PlacementBlockReason::kInvalidPosition;
    return;
  }

  // Snap to nearest valid position
  uint8_t position = zelda3::DoorPositionManager::SnapToNearestPosition(
      canvas_x, canvas_y, direction);

  // Validate position
  if (!zelda3::DoorPositionManager::IsValidPosition(position, direction)) {
    placement_block_reason_ = PlacementBlockReason::kInvalidPosition;
    return;
  }

  if (const absl::Status face_status =
          ValidateDoorTypeForFace(preview_door_type_, direction);
      !face_status.ok()) {
    placement_block_reason_ = PlacementBlockReason::kUnsupportedFace;
    mutation_status_ = face_status;
    return;
  }

  mutation_status_ = zelda3::CheckDoorSlotOccupancy(*room, direction, position,
                                                    preview_door_type_);
  if (!mutation_status_.ok()) {
    placement_block_reason_ = PlacementBlockReason::kSlotOccupied;
    return;
  }

  placement_block_reason_ = PlacementBlockReason::kNone;

  // Create the door
  zelda3::Room::Door new_door;
  new_door.position = position;
  new_door.type = preview_door_type_;
  new_door.direction = direction;

  // Encode bytes for ROM storage
  auto [byte1, byte2] = new_door.EncodeBytes();
  new_door.byte1 = byte1;
  new_door.byte2 = byte2;

  auto candidate = room->GetDoors();
  candidate.push_back(new_door);
  if (!PreflightDoors(candidate)) {
    placement_block_reason_ = PlacementBlockReason::kStorageValidation;
    return;
  }
  room = GetCurrentRoom();
  ctx_->NotifyMutation(MutationDomain::kDoors);

  // Add door to room
  room->AddDoor(new_door);
  TriggerSuccessToast();

  ctx_->NotifyInvalidateCache(MutationDomain::kDoors);
}

bool DoorInteractionHandler::UpdateSnappedPosition(int canvas_x, int canvas_y) {
  zelda3::DoorDirection direction;
  if (!zelda3::DoorPositionManager::DetectWallFromPosition(canvas_x, canvas_y,
                                                           direction)) {
    return false;
  }

  detected_door_direction_ = direction;
  snapped_door_position_ = zelda3::DoorPositionManager::SnapToNearestPosition(
      canvas_x, canvas_y, direction);
  return true;
}

std::pair<int, int> DoorInteractionHandler::GetCurrentDragAnchorPosition()
    const {
  return {
      static_cast<int>(drag_current_pos_.x - drag_grab_offset_from_anchor_.x),
      static_cast<int>(drag_current_pos_.y - drag_grab_offset_from_anchor_.y),
  };
}

void DoorInteractionHandler::DrawSnapIndicators() {
  if (!is_dragging_ || !HasValidContext())
    return;

  const auto [drag_x, drag_y] = GetCurrentDragAnchorPosition();

  zelda3::DoorDirection direction;
  bool is_inner = false;
  if (!zelda3::DoorPositionManager::DetectWallSection(drag_x, drag_y, direction,
                                                      is_inner)) {
    return;
  }

  uint8_t start_pos =
      zelda3::DoorPositionManager::GetSectionStartPosition(direction, is_inner);
  uint8_t nearest_snap = zelda3::DoorPositionManager::SnapToNearestPosition(
      drag_x, drag_y, direction);

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const DungeonCanvasTransform transform = GetCanvasTransform();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  zelda3::DoorType indicator_type = preview_door_type_;
  auto* room = GetCurrentRoom();
  if (room && selected_door_index_.has_value() &&
      *selected_door_index_ < room->GetDoors().size()) {
    indicator_type = room->GetDoors()[*selected_door_index_].type;
  }
  // Draw indicators for 6 positions in this section
  for (uint8_t i = 0; i < 6; ++i) {
    uint8_t pos = start_pos + i;
    const DoorGhostFootprint slot_footprint = ResolveDoorGhostFootprint(
        pos, direction, indicator_type, expanded_catalog());
    const int pixel_x = slot_footprint.x;
    const int pixel_y = slot_footprint.y;
    const int width = slot_footprint.width;
    const int height = slot_footprint.height;

    const ImVec2 snap_start = transform.RoomPixelsToScreen(
        ImVec2(static_cast<float>(pixel_x), static_cast<float>(pixel_y)));
    const ImVec2 snap_size = transform.RoomSizeToScreen(
        ImVec2(static_cast<float>(width), static_cast<float>(height)));
    const ImVec2 snap_end(snap_start.x + snap_size.x,
                          snap_start.y + snap_size.y);

    if (pos == nearest_snap) {
      draw_list->AddRect(snap_start, snap_end,
                         ImGui::GetColorU32(static_cast<ImVec4>(
                             theme.dungeon.selection_primary.WithAlpha(0.75f))),
                         0.0f, 2.5f);
    } else {
      draw_list->AddRect(snap_start, snap_end,
                         ImGui::GetColorU32(static_cast<ImVec4>(
                             theme.text_primary.WithAlpha(0.25f))),
                         0.0f, 1.0f);
    }
  }
}

}  // namespace yaze::editor
