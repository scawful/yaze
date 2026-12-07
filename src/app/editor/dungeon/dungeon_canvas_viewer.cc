#include "dungeon_canvas_viewer.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_connection_edit.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "zelda3/dungeon/dimension_service.h"

namespace yaze::editor {

namespace {

constexpr double kChangePingDurationSeconds = 0.42;
constexpr int kDungeonCanvasPixelSize = 512;
constexpr size_t kRecentRoomLimit = 5;
constexpr float kRoomArrivalCardinalOffsetPx = 22.0f;
constexpr float kRoomArrivalJumpOffsetPx = 10.0f;
constexpr float kRoomArrivalRestPx = 0.1f;
constexpr float kRoomArrivalRestVelocity = 0.5f;
constexpr gui::SpringConfig kRoomArrivalSpring{320.0f, 1.0f, 1.0f, 0.05f};

bool HasSameObjectIdentity(const zelda3::RoomObject& lhs,
                           const zelda3::RoomObject& rhs) {
  return lhs.id_ == rhs.id_ && lhs.x() == rhs.x() && lhs.y() == rhs.y() &&
         lhs.size() == rhs.size() && lhs.GetLayerValue() == rhs.GetLayerValue();
}

bool HasSameSpriteIdentity(const zelda3::Sprite& lhs,
                           const zelda3::Sprite& rhs) {
  return lhs.id() == rhs.id() && lhs.x() == rhs.x() && lhs.y() == rhs.y() &&
         lhs.subtype() == rhs.subtype() && lhs.layer() == rhs.layer() &&
         lhs.key_drop() == rhs.key_drop() && lhs.deleted() == rhs.deleted();
}

bool HasSameItemIdentity(const zelda3::PotItem& lhs,
                         const zelda3::PotItem& rhs) {
  return lhs.position == rhs.position && lhs.item == rhs.item;
}

bool HasSameDoorIdentity(const zelda3::Room::Door& lhs,
                         const zelda3::Room::Door& rhs) {
  return lhs.position == rhs.position && lhs.type == rhs.type &&
         lhs.direction == rhs.direction && lhs.byte1 == rhs.byte1 &&
         lhs.byte2 == rhs.byte2;
}

DungeonCanvasViewer::ChangePingRect ClampChangePingRect(int pixel_x,
                                                        int pixel_y,
                                                        int pixel_w,
                                                        int pixel_h) {
  const int x = std::clamp(pixel_x, 0, kDungeonCanvasPixelSize - 1);
  const int y = std::clamp(pixel_y, 0, kDungeonCanvasPixelSize - 1);
  const int w =
      std::clamp(pixel_w, 1, std::max(1, kDungeonCanvasPixelSize - x));
  const int h =
      std::clamp(pixel_h, 1, std::max(1, kDungeonCanvasPixelSize - y));
  return DungeonCanvasViewer::ChangePingRect{x, y, w, h};
}

}  // namespace

DungeonCanvasViewer::~DungeonCanvasViewer() {
  ClearRoomArrivalTransition();
}

DungeonCanvasViewer::RoomTransitionDirection
DungeonCanvasViewer::ComputeRoomTransitionDirection(int from_room_id,
                                                    int to_room_id) {
  if (from_room_id < 0 || to_room_id < 0 || from_room_id == to_room_id) {
    return {};
  }
  if (NeighborRoomId(from_room_id, zelda3::DoorDirection::North) ==
      to_room_id) {
    return {0, -1, true};
  }
  if (NeighborRoomId(from_room_id, zelda3::DoorDirection::South) ==
      to_room_id) {
    return {0, 1, true};
  }
  if (NeighborRoomId(from_room_id, zelda3::DoorDirection::West) == to_room_id) {
    return {-1, 0, true};
  }
  if (NeighborRoomId(from_room_id, zelda3::DoorDirection::East) == to_room_id) {
    return {1, 0, true};
  }
  return {};
}

void DungeonCanvasViewer::ClearRoomArrivalTransition() {
  if (!arrival_anim_panel_key_.empty()) {
    gui::GetAnimator().ClearAnimationsForPanel(arrival_anim_panel_key_);
  }
  room_arrival_active_ = false;
  room_arrival_from_room_id_ = -1;
  room_arrival_to_room_id_ = -1;
  room_arrival_direction_ = {};
  room_arrival_offset_ = ImVec2(0.0f, 0.0f);
  room_arrival_initial_magnitude_ = 0.0f;
}

void DungeonCanvasViewer::TriggerRoomArrivalTransition(int from_room_id,
                                                       int to_room_id) {
  if (from_room_id < 0 || to_room_id < 0 || from_room_id == to_room_id) {
    ClearRoomArrivalTransition();
    return;
  }

  auto& animator = gui::GetAnimator();
  if (animator.reduced_motion() || !animator.IsEnabled()) {
    ClearRoomArrivalTransition();
    return;
  }

  if (arrival_anim_panel_key_.empty()) {
    arrival_anim_panel_key_ = absl::StrFormat("dungeon_room_arrival_%p",
                                              static_cast<const void*>(this));
  }

  const RoomTransitionDirection dir =
      ComputeRoomTransitionDirection(from_room_id, to_room_id);
  const float initial_x = dir.is_cardinal ? static_cast<float>(dir.dx) *
                                                kRoomArrivalCardinalOffsetPx
                                          : 0.0f;
  const float initial_y = dir.is_cardinal ? static_cast<float>(dir.dy) *
                                                kRoomArrivalCardinalOffsetPx
                                          : kRoomArrivalJumpOffsetPx;

  animator.ClearAnimationsForPanel(arrival_anim_panel_key_);
  (void)animator.AnimateSpring(arrival_anim_panel_key_, "arrival_x", initial_x,
                               kRoomArrivalSpring);
  (void)animator.AnimateSpring(arrival_anim_panel_key_, "arrival_y", initial_y,
                               kRoomArrivalSpring);

  room_arrival_active_ = true;
  room_arrival_from_room_id_ = from_room_id;
  room_arrival_to_room_id_ = to_room_id;
  room_arrival_direction_ = dir;
  room_arrival_offset_ = ImVec2(initial_x, initial_y);
  room_arrival_initial_magnitude_ = std::hypot(initial_x, initial_y);
}

ImVec2 DungeonCanvasViewer::StepRoomArrivalOffset() {
  if (!room_arrival_active_) {
    return ImVec2(0.0f, 0.0f);
  }
  auto& animator = gui::GetAnimator();
  if (animator.reduced_motion() || !animator.IsEnabled()) {
    ClearRoomArrivalTransition();
    return ImVec2(0.0f, 0.0f);
  }

  const float ox = animator.AnimateSpring(arrival_anim_panel_key_, "arrival_x",
                                          0.0f, kRoomArrivalSpring);
  const float oy = animator.AnimateSpring(arrival_anim_panel_key_, "arrival_y",
                                          0.0f, kRoomArrivalSpring);
  const float vx = animator.GetVelocity(arrival_anim_panel_key_, "arrival_x");
  const float vy = animator.GetVelocity(arrival_anim_panel_key_, "arrival_y");
  room_arrival_offset_ = ImVec2(ox, oy);

  if (std::abs(ox) <= kRoomArrivalRestPx &&
      std::abs(oy) <= kRoomArrivalRestPx &&
      std::abs(vx) <= kRoomArrivalRestVelocity &&
      std::abs(vy) <= kRoomArrivalRestVelocity) {
    ClearRoomArrivalTransition();
    return ImVec2(0.0f, 0.0f);
  }
  return room_arrival_offset_;
}

void DungeonCanvasViewer::ReturnToSelectMode() {
  annotation_tool_.Stop();
  crumble_floor_view_.Stop();
  CancelRoomEditGesturesForTool();
}

bool DungeonCanvasViewer::is_minecart_track_editing() const {
  return minecart_track_panel_ != nullptr &&
         (minecart_track_panel_->canvas_editing() ||
          minecart_track_panel_->collision_stamping());
}

void DungeonCanvasViewer::CancelMinecartNodeDrag() {
  if (minecart_track_panel_)
    minecart_track_panel_->CancelNodeDrag(this);
}

absl::StatusOr<std::string> DungeonCanvasViewer::ExportRoomDocument(
    int room_id) {
  if (!room_document_export_callback_ || !rooms_ || room_id < 0 ||
      room_id >= static_cast<int>(rooms_->size())) {
    return absl::FailedPreconditionError("Room export is unavailable");
  }
  return room_document_export_callback_(room_id);
}

absl::StatusOr<DungeonRoomTransferPlan>
DungeonCanvasViewer::PreviewRoomTransfer(
    int source_room_id, const std::string& json,
    const DungeonRoomTransferOptions& options) {
  const auto* context =
      object_interaction_.entity_coordinator().tile_handler().context();
  if (header_read_only_ || !room_transfer_preview_callback_ || !context ||
      context->current_room_id != current_room_id_) {
    return absl::FailedPreconditionError(
        "Room replacement is not editable in this view");
  }
  return room_transfer_preview_callback_(current_room_id_, source_room_id, json,
                                         options);
}

absl::Status DungeonCanvasViewer::ApplyRoomTransfer(
    const DungeonRoomTransferPlan& plan) {
  const auto* context =
      object_interaction_.entity_coordinator().tile_handler().context();
  if (header_read_only_ || !room_transfer_apply_callback_ || !context ||
      context->current_room_id != current_room_id_ ||
      plan.target_room_id != current_room_id_) {
    return absl::FailedPreconditionError(
        "Room replacement is not editable in this view");
  }
  return room_transfer_apply_callback_(plan);
}

absl::StatusOr<DungeonConnectionPlan>
DungeonCanvasViewer::PreviewDoorConnection(
    const DungeonConnectionRequest& request) {
  const auto* context =
      object_interaction_.entity_coordinator().tile_handler().context();
  if (!door_connection_preview_callback_ || !context ||
      request.source_room_id != current_room_id_ ||
      context->current_room_id != current_room_id_) {
    return absl::FailedPreconditionError(
        "Open this room in the canvas to preview its connection");
  }
  return door_connection_preview_callback_(request);
}

absl::Status DungeonCanvasViewer::ApplyDoorConnection(
    const DungeonConnectionPlan& plan) {
  const auto* context =
      object_interaction_.entity_coordinator().tile_handler().context();
  if (header_read_only_ || !door_connection_apply_callback_ || !context ||
      plan.request.source_room_id != current_room_id_ ||
      context->current_room_id != current_room_id_) {
    return absl::FailedPreconditionError(
        "Door connections are not editable in this view");
  }
  return door_connection_apply_callback_(plan);
}

absl::Status DungeonCanvasViewer::EditRoomMetadata(
    int room_id, const RoomMetadataEdit& edit) {
  if (header_read_only_ || !metadata_edit_callback_ || !rooms_ ||
      !rooms_->GetIfLoaded(room_id)) {
    return absl::FailedPreconditionError("Room properties are not editable");
  }
  return metadata_edit_callback_(room_id, edit);
}

absl::Status DungeonCanvasViewer::EditRoomMetadataBatch(
    const std::vector<RoomMetadataRequest>& requests) {
  if (header_read_only_ || !metadata_batch_edit_callback_ || !rooms_) {
    return absl::FailedPreconditionError("Room properties are not editable");
  }
  for (const auto& request : requests) {
    if (!rooms_->GetIfLoaded(request.room_id)) {
      return absl::FailedPreconditionError("Room properties are not loaded");
    }
  }
  return metadata_batch_edit_callback_(requests);
}

absl::Status DungeonCanvasViewer::EditChest(int room_id, size_t index,
                                            uint8_t item_id, bool big_chest) {
  if (header_read_only_ || !chest_edit_callback_ || !rooms_ ||
      !rooms_->GetIfLoaded(room_id)) {
    return absl::FailedPreconditionError("Chest contents are not editable");
  }
  return chest_edit_callback_(room_id, index, item_id, big_chest);
}

absl::Status DungeonCanvasViewer::DeleteChest(int room_id, size_t index) {
  if (header_read_only_ || !chest_delete_callback_ || !rooms_ ||
      !rooms_->GetIfLoaded(room_id)) {
    return absl::FailedPreconditionError("Chests are not editable");
  }
  return chest_delete_callback_(room_id, index);
}

void DungeonCanvasViewer::RecordVisitedRoom(int room_id) {
  const int room_count =
      rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
  if (room_id < 0 || room_id >= room_count) {
    return;
  }

  recently_visited_rooms_.erase(
      std::remove(recently_visited_rooms_.begin(),
                  recently_visited_rooms_.end(), room_id),
      recently_visited_rooms_.end());
  recently_visited_rooms_.insert(recently_visited_rooms_.begin(), room_id);
  if (recently_visited_rooms_.size() > kRecentRoomLimit) {
    recently_visited_rooms_.resize(kRecentRoomLimit);
  }
}

void DungeonCanvasViewer::SetProject(const project::YazeProject* project) {
  if (project_ != project) {
    crumble_floor_view_.Reset();
    room_state_preview_.Reset();
    preview_composite_output_.Retire();
    InvalidateExternalSpriteResources();
  }
  project_ = project;
  ApplyTrackCollisionConfig();
}

void DungeonCanvasViewer::InvalidateExternalSpriteResources() {
  sprite_preview_resources_.SetContext({}, {}, {});
  sprite_preview_cache_.Clear();
  item_preview_cache_.Clear();
}

zelda3::RoomLayerManager& DungeonCanvasViewer::GetRoomLayerManager(
    int room_id) {
  auto& state = room_layer_managers_[room_id];
  const auto* room = rooms_ ? rooms_->GetIfMaterialized(room_id) : nullptr;
  // Initialize before controls can edit the manager. Reapply room defaults only
  // when the header changes, not on every draw, so manual blend choices persist.
  if (room && (!state.room_settings ||
               state.room_settings->first != room->layer_merging() ||
               state.room_settings->second != room->effect())) {
    state.manager.ApplyLayerMerging(room->layer_merging());
    state.manager.ApplyRoomEffect(room->effect());
    state.room_settings = std::make_pair(room->layer_merging(), room->effect());
  }
  if (room) {
    // Objects and tag2 can change the game's layer registers without changing
    // the merge mode or effect. Refresh only this derived state so manual
    // visibility and blend settings survive object edits.
    state.manager.ApplyGameLayerRegisters(room->GameLayerRegisters());
  }
  return state.manager;
}

void DungeonCanvasViewer::TriggerChangePing() {
  change_ping_rects_.clear();
  change_ping_start_time_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}

void DungeonCanvasViewer::TriggerCanvasPingRect(int pixel_x, int pixel_y,
                                                int pixel_w, int pixel_h) {
  change_ping_rects_.clear();
  change_ping_rects_.push_back(
      ClampChangePingRect(pixel_x, pixel_y, pixel_w, pixel_h));
  change_ping_start_time_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}

void DungeonCanvasViewer::TriggerCanvasPingRects(
    const std::vector<ChangePingRect>& rects) {
  change_ping_rects_.clear();
  change_ping_rects_.reserve(rects.size());
  for (const ChangePingRect& rect : rects) {
    change_ping_rects_.push_back(
        ClampChangePingRect(rect.x, rect.y, rect.w, rect.h));
  }
  if (change_ping_rects_.empty()) {
    change_ping_start_time_ = -1.0;
    return;
  }
  change_ping_start_time_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}

void DungeonCanvasViewer::TriggerObjectChangePing(
    const std::vector<zelda3::RoomObject>& previous_objects,
    const std::vector<zelda3::RoomObject>& next_objects) {
  change_ping_rects_.clear();

  auto append_object_rect = [this](const zelda3::RoomObject& object) {
    const auto [x, y, w, h] =
        zelda3::DimensionService::Get().GetSelectionBoundsPixels(object);
    change_ping_rects_.push_back(
        ClampChangePingRect(x, y, std::max(w, 8), std::max(h, 8)));
  };

  // Inserting or removing an object shifts the indices of an unchanged tail.
  size_t old_end = previous_objects.size();
  size_t new_end = next_objects.size();
  while (old_end && new_end &&
         HasSameObjectIdentity(previous_objects[old_end - 1],
                               next_objects[new_end - 1])) {
    --old_end;
    --new_end;
  }
  const size_t count = std::max(old_end, new_end);
  for (size_t i = 0; i < count; ++i) {
    const bool has_previous = i < old_end;
    const bool has_next = i < new_end;
    if (has_previous && has_next &&
        HasSameObjectIdentity(previous_objects[i], next_objects[i])) {
      continue;
    }
    if (has_previous) {
      append_object_rect(previous_objects[i]);
    }
    if (has_next) {
      append_object_rect(next_objects[i]);
    }
  }

  if (change_ping_rects_.empty()) {
    change_ping_start_time_ = -1.0;
    return;
  }

  change_ping_start_time_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}

void DungeonCanvasViewer::TriggerSpriteChangePing(
    const std::vector<zelda3::Sprite>& previous_sprites,
    const std::vector<zelda3::Sprite>& next_sprites) {
  std::vector<ChangePingRect> rects;
  auto append_sprite_rect = [&rects](const zelda3::Sprite& sprite) {
    rects.push_back(ChangePingRect{sprite.x() * 16, sprite.y() * 16, 16, 16});
  };

  size_t old_end = previous_sprites.size();
  size_t new_end = next_sprites.size();
  while (old_end && new_end &&
         HasSameSpriteIdentity(previous_sprites[old_end - 1],
                               next_sprites[new_end - 1])) {
    --old_end;
    --new_end;
  }
  const size_t count = std::max(old_end, new_end);
  for (size_t i = 0; i < count; ++i) {
    const bool has_previous = i < old_end;
    const bool has_next = i < new_end;
    if (has_previous && has_next &&
        HasSameSpriteIdentity(previous_sprites[i], next_sprites[i])) {
      continue;
    }
    if (has_previous) {
      append_sprite_rect(previous_sprites[i]);
    }
    if (has_next) {
      append_sprite_rect(next_sprites[i]);
    }
  }
  TriggerCanvasPingRects(rects);
}

void DungeonCanvasViewer::TriggerItemChangePing(
    const std::vector<zelda3::PotItem>& previous_items,
    const std::vector<zelda3::PotItem>& next_items) {
  std::vector<ChangePingRect> rects;
  auto append_item_rect = [&rects](const zelda3::PotItem& item) {
    rects.push_back(ChangePingRect{item.GetPixelX(), item.GetPixelY(), 16, 16});
  };

  size_t old_end = previous_items.size();
  size_t new_end = next_items.size();
  while (old_end && new_end &&
         HasSameItemIdentity(previous_items[old_end - 1],
                             next_items[new_end - 1])) {
    --old_end;
    --new_end;
  }
  const size_t count = std::max(old_end, new_end);
  for (size_t i = 0; i < count; ++i) {
    const bool has_previous = i < old_end;
    const bool has_next = i < new_end;
    if (has_previous && has_next &&
        HasSameItemIdentity(previous_items[i], next_items[i])) {
      continue;
    }
    if (has_previous) {
      append_item_rect(previous_items[i]);
    }
    if (has_next) {
      append_item_rect(next_items[i]);
    }
  }
  TriggerCanvasPingRects(rects);
}

void DungeonCanvasViewer::TriggerDoorChangePing(
    const std::vector<zelda3::Room::Door>& previous_doors,
    const std::vector<zelda3::Room::Door>& next_doors) {
  std::vector<ChangePingRect> rects;
  auto append_door_rect = [&rects](const zelda3::Room::Door& door) {
    const auto [x, y, w, h] = door.GetEditorBounds();
    rects.push_back(ChangePingRect{x, y, std::max(w, 8), std::max(h, 8)});
  };

  size_t old_end = previous_doors.size();
  size_t new_end = next_doors.size();
  while (old_end && new_end &&
         HasSameDoorIdentity(previous_doors[old_end - 1],
                             next_doors[new_end - 1])) {
    --old_end;
    --new_end;
  }
  const size_t count = std::max(old_end, new_end);
  for (size_t i = 0; i < count; ++i) {
    const bool has_previous = i < old_end;
    const bool has_next = i < new_end;
    if (has_previous && has_next &&
        HasSameDoorIdentity(previous_doors[i], next_doors[i])) {
      continue;
    }
    if (has_previous) {
      append_door_rect(previous_doors[i]);
    }
    if (has_next) {
      append_door_rect(next_doors[i]);
    }
  }
  TriggerCanvasPingRects(rects);
}

void DungeonCanvasViewer::TriggerCollisionChangePing(
    const zelda3::CustomCollisionMap& previous_map,
    const zelda3::CustomCollisionMap& next_map) {
  int min_tx = 64;
  int min_ty = 64;
  int max_tx = -1;
  int max_ty = -1;
  for (size_t offset = 0; offset < previous_map.tiles.size(); ++offset) {
    if (previous_map.tiles[offset] == next_map.tiles[offset] &&
        previous_map.HasOverride(offset) == next_map.HasOverride(offset)) {
      continue;
    }
    const int tx = static_cast<int>(offset % 64);
    const int ty = static_cast<int>(offset / 64);
    min_tx = std::min(min_tx, tx);
    min_ty = std::min(min_ty, ty);
    max_tx = std::max(max_tx, tx);
    max_ty = std::max(max_ty, ty);
  }
  if (max_tx < min_tx || max_ty < min_ty) {
    change_ping_rects_.clear();
    change_ping_start_time_ = -1.0;
    return;
  }
  TriggerCanvasPingRect(min_tx * 8, min_ty * 8, (max_tx - min_tx + 1) * 8,
                        (max_ty - min_ty + 1) * 8);
}

void DungeonCanvasViewer::TriggerWaterFillChangePing(
    const std::vector<uint16_t>& previous_offsets,
    const std::vector<uint16_t>& next_offsets) {
  int min_tx = 64;
  int min_ty = 64;
  int max_tx = -1;
  int max_ty = -1;
  auto record_offset = [&](uint16_t offset) {
    if (offset >= 64 * 64) {
      return;
    }
    const int tx = static_cast<int>(offset % 64);
    const int ty = static_cast<int>(offset / 64);
    min_tx = std::min(min_tx, tx);
    min_ty = std::min(min_ty, ty);
    max_tx = std::max(max_tx, tx);
    max_ty = std::max(max_ty, ty);
  };

  size_t i = 0;
  size_t j = 0;
  while (i < previous_offsets.size() && j < next_offsets.size()) {
    if (previous_offsets[i] == next_offsets[j]) {
      ++i;
      ++j;
    } else if (previous_offsets[i] < next_offsets[j]) {
      record_offset(previous_offsets[i++]);
    } else {
      record_offset(next_offsets[j++]);
    }
  }
  while (i < previous_offsets.size()) {
    record_offset(previous_offsets[i++]);
  }
  while (j < next_offsets.size()) {
    record_offset(next_offsets[j++]);
  }

  if (max_tx < min_tx || max_ty < min_ty) {
    change_ping_rects_.clear();
    change_ping_start_time_ = -1.0;
    return;
  }
  TriggerCanvasPingRect(min_tx * 8, min_ty * 8, (max_tx - min_tx + 1) * 8,
                        (max_ty - min_ty + 1) * 8);
}

void DungeonCanvasViewer::ApplyTrackCollisionConfig() {
  auto apply_list = [](std::array<bool, 256>& dest,
                       const std::vector<uint16_t>& values) {
    dest.fill(false);
    for (uint16_t value : values) {
      if (value < 256) {
        dest[value] = true;
      }
    }
  };
  auto ids_valid = [](const std::vector<uint16_t>& values) {
    std::array<bool, 256> seen{};
    for (uint16_t value : values) {
      if (value >= seen.size() || seen[value]) {
        return false;
      }
      seen[value] = true;
    }
    return true;
  };

  std::vector<uint16_t> default_track_tile_list;
  for (uint16_t tile = 0xB0; tile <= 0xBE; ++tile) {
    default_track_tile_list.push_back(tile);
  }
  const std::vector<uint16_t> default_stop_tile_list = {0xB7, 0xB8, 0xB9, 0xBA};
  const std::vector<uint16_t> default_switch_tile_list = {0xD0, 0xD1, 0xD2,
                                                          0xD3};

  const auto& track_tiles =
      (project_ && !project_->dungeon_overlay.track_tiles.empty())
          ? project_->dungeon_overlay.track_tiles
          : default_track_tile_list;
  apply_list(track_collision_config_.track_tiles, track_tiles);
  track_tile_order_ = track_tiles;

  const auto& stop_tiles =
      (project_ && !project_->dungeon_overlay.track_stop_tiles.empty())
          ? project_->dungeon_overlay.track_stop_tiles
          : default_stop_tile_list;
  apply_list(track_collision_config_.stop_tiles, stop_tiles);

  const auto& switch_tiles =
      (project_ && !project_->dungeon_overlay.track_switch_tiles.empty())
          ? project_->dungeon_overlay.track_switch_tiles
          : default_switch_tile_list;
  apply_list(track_collision_config_.switch_tiles, switch_tiles);
  switch_tile_order_ = switch_tiles;

  track_direction_map_enabled_ =
      (track_tile_order_.size() == default_track_tile_list.size()) &&
      (switch_tile_order_.size() == default_switch_tile_list.size()) &&
      ids_valid(track_tile_order_) && ids_valid(switch_tile_order_);

  minecart_sprite_ids_.reset();
  std::vector<uint16_t> minecart_ids = {0xA3};
  if (project_ && !project_->dungeon_overlay.minecart_sprite_ids.empty()) {
    minecart_ids = project_->dungeon_overlay.minecart_sprite_ids;
  }
  for (uint16_t id : minecart_ids) {
    if (id < minecart_sprite_ids_.size()) {
      minecart_sprite_ids_[id] = true;
    }
  }

  collision_overlay_cache_.clear();
}

void DungeonCanvasViewer::Draw(int room_id) {
  DrawDungeonCanvas(room_id);
}

void DungeonCanvasViewer::RefreshRomBackedState(Rom* rom,
                                                zelda3::GameData* game_data,
                                                DungeonRoomStore* rooms,
                                                int room_id) {
  if (minecart_track_panel_)
    minecart_track_panel_->CancelNodePlacement();
  // Refresh can replace Room values in place while all backing pointers stay
  // identical. Discard presentation stamps before those replacements occur.
  CancelMinecartGesture();
  ResetRoomCompositeOutputs();
  connection_editor_state_ = {};
  room_transfer_state_ = {};
  chest_editor_state_ = {};
  chest_edit_dialog_state_ = {};
  InvalidateExternalSpriteResources();
  ClearPreviewObject();
  object_interaction_.CancelPlacement();
  object_interaction_.mode_manager().CancelCurrentMode();
  object_interaction_.ClearSelection();
  object_interaction_.entity_coordinator().ClearAllEntitySelections();

  SetRom(rom);
  SetGameData(game_data);
  SetRooms(rooms);
  current_room_id_ = room_id;
  object_interaction_.SetCurrentRoom(rooms, room_id);

  collision_overlay_cache_.clear();
  object_render_cache_.clear();
  room_layer_managers_.clear();
  last_palette_hash_ = 0;
  prev_blockset_ = -1;
  prev_palette_ = -1;
  prev_layout_ = -1;
  prev_spriteset_ = -1;
  last_connected_matrix_room_id_ = -1;
  change_ping_rects_.clear();
  change_ping_start_time_ = -1.0;
  ClearRoomArrivalTransition();
}

void DungeonCanvasViewer::ResetRoomCompositeOutputs() {
  primary_composite_output_.Retire();
  preview_composite_output_.Retire();
  room_state_preview_.InvalidateRender();
  connected_composite_outputs_.clear();
  connected_composite_prune_frame_ = -1;
}

void DungeonCanvasViewer::PruneConnectedRoomCompositeOutputs() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  const int frame = ImGui::GetFrameCount();
  if (connected_composite_prune_frame_ == frame) {
    return;
  }
  connected_composite_prune_frame_ = frame;

  // Keep one completed-frame grace period. This bounds the cache to the union
  // of recently visible rooms without retiring a texture still referenced by
  // another deferred ImGui draw in this frame.
  std::erase_if(connected_composite_outputs_, [frame](const auto& item) {
    return item.second.last_used_frame >= 0 &&
           item.second.last_used_frame < frame - 1;
  });
}

void DungeonCanvasViewer::DrawDungeonCanvas(int room_id) {
  const int previous_room_id = current_room_id_;
  current_room_id_ = room_id;
  if (!ValidateRoomCanvasRequest(room_id)) {
    return;
  }
  if (previous_room_id >= 0 && previous_room_id != room_id &&
      !(room_arrival_active_ &&
        room_arrival_from_room_id_ == previous_room_id &&
        room_arrival_to_room_id_ == room_id)) {
    TriggerRoomArrivalTransition(previous_room_id, room_id);
  }
  RecordVisitedRoom(room_id);
  PruneConnectedRoomCompositeOutputs();

  ImGui::BeginGroup();
  SyncCanvasConfigFromViewerState();
  zelda3::Room* active_room = PrepareActiveRoomForCanvasFrame(room_id);
  room_state_preview_.Sync(rom_, game_data_, project_);
  if (header_visible_)
    DrawCompactLayerToggles(room_id);
  if (header_visible_ && minecart_track_panel_ && object_interaction_enabled_) {
    bool tracks = minecart_track_panel_->canvas_editing();
    if (ImGui::Checkbox("Tracks##canvas_tracks", &tracks)) {
      object_interaction_.HandleMouseRelease();
      object_interaction_.CancelPlacement();
      object_interaction_.mode_manager().CancelCurrentMode();
      minecart_track_panel_->set_canvas_editing(tracks);
      if (tracks) {
        crumble_floor_view_.Stop();
        annotation_tool_.Stop();
      }
      CancelMinecartGesture();
    }
  }
  ImGui::EndGroup();

  // BeginCanvas renders context-menu callbacks before the room draw pass. Bind
  // this viewer's bitmap and palette first so issue capture cannot sample a
  // compare viewer or auxiliary preview left active by the previous frame.
  if (active_room != nullptr) {
    PrepareRoomCompositeBitmap(room_id);
  }

  if (show_crumble_floor_ && active_room != nullptr) {
    crumble_floor_view_.Sync(rom_, project_, *active_room);
    const bool was_rehearsing = crumble_floor_view_.rehearsing();
    crumble_floor_view_.DrawControls(object_interaction_enabled_);
    if (!was_rehearsing && crumble_floor_view_.rehearsing()) {
      annotation_tool_.Stop();
      object_interaction_.HandleMouseRelease();
      object_interaction_.CancelPlacement();
      object_interaction_.mode_manager().CancelCurrentMode();
      object_interaction_.ClearSelection();
      object_interaction_.entity_coordinator().ClearAllEntitySelections();
      CancelMinecartGesture();
      if (minecart_track_panel_) {
        minecart_track_panel_->set_canvas_editing(false);
        minecart_track_panel_->set_collision_stamping(false);
        minecart_track_panel_->CancelNodePlacement();
      }
    }
  }

  DrawAnnotationControls(room_id);

  // A room-state preview is a detached, read-only room. The saved room's
  // edit menu and tools stay off the canvas until the saved room is back.
  const bool previewing_state =
      active_room != nullptr && IsPreviewingRoomState(room_id);
  if (previewing_state) {
    canvas_.ClearContextMenuItems();
    gui::CanvasMenuItem back_item(
        "Back to saved room", ICON_MD_EDIT,
        [this, room_id]() { SelectRoomState(room_id, std::string()); });
    canvas_.AddContextMenuItem(std::move(back_item));
  } else {
    PopulateCanvasContextMenu(room_id);
  }

  // Workbench, Standalone, and Compare share one fitted, centered viewport.
  // Free navigation belongs to Overview, not an ImGui bitmap scrollbar.
  bool viewport_visible = false;
  {
    gui::StyleVarGuard padding_guard(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    viewport_visible = ImGui::BeginChild(
        "##DungeonRoomViewport", ImVec2(0, 0), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  }
  if (!viewport_visible) {
    ImGui::EndChild();
    return;
  }
  const auto frame_opts = BuildRoomCanvasFrameOptions();
  UpdateRoomCanvasViewport(*frame_opts.viewport_size);
  auto canvas_rt = gui::BeginCanvas(canvas_, frame_opts);
  const bool pointer_pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                               ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                               ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
  UpdateRoomCanvasShortcutFocus(canvas_rt.hovered, pointer_pressed,
                                ImGui::GetFrameCount());
  SyncCanvasCaptureRegion(canvas_rt);
  ConsumePendingCanvasScroll(canvas_rt);
  object_interaction_.SetCurrentRoom(rooms_, room_id);
  HandleRoomCanvasNavigation(canvas_rt);

  touch_handler_.ProcessForCanvas(canvas_rt.canvas_p0, canvas_rt.canvas_sz,
                                  canvas_rt.hovered);
  touch_handler_.Update();

  DrawHeaderHiddenMetadataHud(room_id);
  DrawPersistentDebugWindows(room_id);

  if (previewing_state) {
    DrawRoomStatePreviewContent(canvas_rt, room_id);
  } else if (active_room != nullptr) {
    DrawRoomCanvasContent(canvas_rt, *active_room, room_id);
    DrawRoomCanvasOverlays(canvas_rt, *active_room, room_id);
    DrawChangePingOverlay(canvas_rt, *active_room);
  }
  DrawRoomArrivalCueOverlay(canvas_rt);

  DrawCoordinateOverlayHud(room_id);

  gui::EndCanvas(canvas_, canvas_rt, frame_opts);
  ImGui::EndChild();
  SyncViewerStateFromCanvasConfig();
  DrawDungeonRoomTransferPopup(*this);
  DrawChestEditorPopup();
}

void DungeonCanvasViewer::UpdateRoomCanvasShortcutFocus(bool hovered,
                                                        bool pointer_pressed,
                                                        int frame_index) {
  room_canvas_last_draw_frame_ = frame_index;
  if (pointer_pressed) {
    room_canvas_shortcut_focus_ = hovered;
  }
}

void DungeonCanvasViewer::CancelRoomEditGesturesForTool() {
  object_interaction_.HandleMouseRelease();
  object_interaction_.CancelPlacement();
  object_interaction_.mode_manager().CancelCurrentMode();
  CancelMinecartGesture();
  if (minecart_track_panel_) {
    minecart_track_panel_->set_canvas_editing(false);
    minecart_track_panel_->set_collision_stamping(false);
    minecart_track_panel_->CancelNodePlacement();
  }
}

void DungeonCanvasViewer::DrawAnnotationControls(int room_id) {
  annotation_tool_.Sync(project_, {core::AnnotationTargetKind::kRoom, room_id},
                        core::kAnnotationRoomTiles, core::kAnnotationRoomTiles);
  if (!header_visible_)
    return;
  const bool was_active = annotation_tool_.active();
  annotation_tool_.DrawControls(object_interaction_enabled_);
  if (!was_active && annotation_tool_.active()) {
    // Annotating takes the pointer: end any room edit in flight first. Room
    // object selection is left alone so it is still there afterwards.
    CancelRoomEditGesturesForTool();
    crumble_floor_view_.Stop();
  }
}

bool DungeonCanvasViewer::HasRoomCanvasShortcutFocusForFrame(
    int frame_index) const {
  // While annotating, Delete and Escape belong to the annotation tool.
  return object_interaction_enabled_ && !crumble_floor_view_.rehearsing() &&
         !IsPreviewingRoomState(current_room_id_) &&
         !annotation_tool_.active() && room_canvas_shortcut_focus_ &&
         room_canvas_last_draw_frame_ == frame_index;
}

void DungeonCanvasViewer::DrawChangePingOverlay(
    const gui::CanvasRuntime& canvas_rt, const zelda3::Room& room) {
  if (!canvas_rt.draw_list || change_ping_start_time_ < 0.0 ||
      !ImGui::GetCurrentContext()) {
    return;
  }

  const double elapsed = ImGui::GetTime() - change_ping_start_time_;
  if (elapsed >= kChangePingDurationSeconds) {
    change_ping_start_time_ = -1.0;
    change_ping_rects_.clear();
    return;
  }

  std::vector<ChangePingRect> rects = change_ping_rects_;
  if (rects.empty()) {
    const auto& objects = room.GetTileObjects();
    for (size_t index : object_interaction_.GetSelectedObjectIndices()) {
      if (index >= objects.size()) {
        continue;
      }
      const auto [x, y, w, h] =
          zelda3::DimensionService::Get().GetSelectionBoundsPixels(
              objects[index]);
      rects.push_back(ChangePingRect{x, y, std::max(w, 8), std::max(h, 8)});
    }

    auto selected_entities =
        object_interaction_.entity_coordinator().GetSelectedEntities();
    if (selected_entities.empty() && object_interaction_.HasEntitySelection()) {
      selected_entities.push_back(object_interaction_.GetSelectedEntity());
    }
    for (const SelectedEntity entity : selected_entities) {
      switch (entity.type) {
        case EntityType::Door: {
          const auto& doors = room.GetDoors();
          if (entity.index < doors.size()) {
            const auto [x, y, w, h] = doors[entity.index].GetEditorBounds();
            rects.push_back(
                ChangePingRect{x, y, std::max(w, 8), std::max(h, 8)});
          }
          break;
        }
        case EntityType::Sprite: {
          const auto& sprites = room.GetSprites();
          if (entity.index < sprites.size()) {
            rects.push_back(ChangePingRect{sprites[entity.index].x() * 16,
                                           sprites[entity.index].y() * 16, 16,
                                           16});
          }
          break;
        }
        case EntityType::Item: {
          const auto& pot_items = room.GetPotItems();
          if (entity.index < pot_items.size()) {
            rects.push_back(ChangePingRect{pot_items[entity.index].GetPixelX(),
                                           pot_items[entity.index].GetPixelY(),
                                           16, 16});
          }
          break;
        }
        case EntityType::Object:
        case EntityType::None:
          break;
      }
    }
  }

  if (rects.empty()) {
    return;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool animated = gui::GetAnimator().IsEnabled();
  const float progress = std::clamp(
      static_cast<float>(elapsed / kChangePingDurationSeconds), 0.0f, 1.0f);
  const float fade = animated ? (1.0f - progress) * (1.0f - progress) : 1.0f;

  ImVec4 border = theme.dungeon.selection_primary;
  border.w = (animated ? 0.85f : 0.70f) * fade;
  const ImU32 border_color = ImGui::GetColorU32(border);

  ImVec4 fill = theme.dungeon.selection_primary;
  fill.w = (animated ? 0.22f : 0.14f) * fade;
  const ImU32 fill_color = ImGui::GetColorU32(fill);

  ImVec4 halo = theme.dungeon.selection_primary;
  halo.w = 0.35f * fade;
  const ImU32 halo_color = ImGui::GetColorU32(halo);
  const float halo_expand = animated ? 3.0f * progress : 0.0f;

  const ImVec2 viewport_min = canvas_rt.canvas_p0;
  const ImVec2 viewport_max(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                            canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);

  constexpr float kMargin = 1.0f;
  for (const ChangePingRect& rect : rects) {
    const ImVec2 min(canvas_rt.canvas_p0.x + canvas_rt.scrolling.x +
                         static_cast<float>(rect.x) * canvas_rt.scale - kMargin,
                     canvas_rt.canvas_p0.y + canvas_rt.scrolling.y +
                         static_cast<float>(rect.y) * canvas_rt.scale -
                         kMargin);
    const ImVec2 max(
        min.x + static_cast<float>(rect.w) * canvas_rt.scale + kMargin * 2.0f,
        min.y + static_cast<float>(rect.h) * canvas_rt.scale + kMargin * 2.0f);

    const bool visible = max.x >= viewport_min.x && min.x <= viewport_max.x &&
                         max.y >= viewport_min.y && min.y <= viewport_max.y;
    if (visible) {
      canvas_rt.draw_list->AddRectFilled(min, max, fill_color, 2.0f);
      canvas_rt.draw_list->AddRect(min, max, border_color, 2.0f, 2.0f);
      if (animated && halo_expand > 0.25f) {
        const ImVec2 halo_min(min.x - halo_expand, min.y - halo_expand);
        const ImVec2 halo_max(max.x + halo_expand, max.y + halo_expand);
        canvas_rt.draw_list->AddRect(halo_min, halo_max, halo_color, 3.0f,
                                     1.0f);
      }
      continue;
    }

    const ImVec2 center(
        canvas_rt.canvas_p0.x + canvas_rt.scrolling.x +
            (static_cast<float>(rect.x) + static_cast<float>(rect.w) * 0.5f) *
                canvas_rt.scale,
        canvas_rt.canvas_p0.y + canvas_rt.scrolling.y +
            (static_cast<float>(rect.y) + static_cast<float>(rect.h) * 0.5f) *
                canvas_rt.scale);
    const float marker_min_x = viewport_min.x + 8.0f;
    const float marker_min_y = viewport_min.y + 8.0f;
    const float marker_max_x = std::max(marker_min_x, viewport_max.x - 8.0f);
    const float marker_max_y = std::max(marker_min_y, viewport_max.y - 8.0f);
    const ImVec2 clamped(std::clamp(center.x, marker_min_x, marker_max_x),
                         std::clamp(center.y, marker_min_y, marker_max_y));
    canvas_rt.draw_list->AddCircleFilled(clamped, 4.0f, fill_color, 12);
    canvas_rt.draw_list->AddCircle(clamped, 4.0f, border_color, 12, 1.5f);
  }
}

void DungeonCanvasViewer::DrawRoomArrivalCueOverlay(
    const gui::CanvasRuntime& canvas_rt) const {
  if (!room_arrival_active_ || !room_arrival_direction_.is_cardinal ||
      room_arrival_initial_magnitude_ <= 0.0f || !canvas_rt.draw_list ||
      !gui::GetAnimator().IsEnabled()) {
    return;
  }
  const float magnitude =
      std::hypot(room_arrival_offset_.x, room_arrival_offset_.y);
  const float ratio =
      std::clamp(magnitude / room_arrival_initial_magnitude_, 0.0f, 1.0f);
  if (ratio <= 0.02f) {
    return;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImVec4 cue = theme.dungeon.selection_primary;
  cue.w = 0.45f * ratio;
  const ImU32 cue_color = ImGui::GetColorU32(cue);

  const ImVec2 vp_min = canvas_rt.canvas_p0;
  const ImVec2 vp_max(canvas_rt.canvas_p0.x + canvas_rt.canvas_sz.x,
                      canvas_rt.canvas_p0.y + canvas_rt.canvas_sz.y);
  constexpr float kEdgeThickness = 3.0f;

  if (room_arrival_direction_.dx > 0) {
    canvas_rt.draw_list->AddRectFilled(
        ImVec2(vp_max.x - kEdgeThickness, vp_min.y), vp_max, cue_color);
  } else if (room_arrival_direction_.dx < 0) {
    canvas_rt.draw_list->AddRectFilled(
        vp_min, ImVec2(vp_min.x + kEdgeThickness, vp_max.y), cue_color);
  } else if (room_arrival_direction_.dy > 0) {
    canvas_rt.draw_list->AddRectFilled(
        ImVec2(vp_min.x, vp_max.y - kEdgeThickness), vp_max, cue_color);
  } else if (room_arrival_direction_.dy < 0) {
    canvas_rt.draw_list->AddRectFilled(
        vp_min, ImVec2(vp_max.x, vp_min.y + kEdgeThickness), cue_color);
  }
}

}  // namespace yaze::editor
