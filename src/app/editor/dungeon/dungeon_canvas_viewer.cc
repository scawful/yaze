#include "dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_art_picker.h"
#include "app/editor/dungeon/inspectors/minecart_ride_gestures.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "app/editor/dungeon/dungeon_connection_edit.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "zelda3/dungeon/dimension_service.h"

namespace yaze::editor {

namespace {

constexpr double kChangePingDurationSeconds = 0.20;
constexpr int kDungeonCanvasPixelSize = 512;
constexpr size_t kRecentRoomLimit = 5;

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

DungeonCanvasViewer::~DungeonCanvasViewer() = default;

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
    CancelRoomPalettePreview();
    project_ = project;
    mechanic_collision_.Reset();
    build_footprints_.reset();
    d4_water_preview_ = {};
    object_interaction_.entity_coordinator().sprite_handler().show_guard_sight =
        false;
    crumble_floor_view_.Reset();
    room_state_preview_.Reset();
    preview_composite_output_.Retire();
    InvalidateExternalSpriteResources();
  }
  ApplyTrackCollisionConfig();
}

// The browser, placement brush and selection inspector must agree on the
// project's variant names, including after a catalog refresh.
const zelda3::SpriteDirectoryEntry* DungeonCanvasViewer::ProjectSpriteEntry(
    int id) const {
  if (!project_ || project_->code_folder.empty()) {
    directory_project_file_.clear();
    directory_code_root_.clear();
    sprite_directory_.clear();
    sprite_directory_problem_.clear();
    return nullptr;
  }
  if (id < 0 || id > 255)
    return nullptr;
  if (directory_project_file_ != project_->filepath ||
      directory_code_root_ != project_->code_folder) {
    directory_project_file_ = project_->filepath;
    directory_code_root_ = project_->code_folder;
    sprite_directory_problem_.clear();
    sprite_directory_ = zelda3::LoadSpriteDirectoryForCodeRoot(
        project_->GetAbsolutePath(directory_code_root_),
        &sprite_directory_problem_);
  }
  return static_cast<size_t>(id) < sprite_directory_.size()
             ? &sprite_directory_[id]
             : nullptr;
}

void DungeonCanvasViewer::InvalidateExternalSpriteResources() {
  directory_project_file_.clear();
  directory_code_root_.clear();
  sprite_directory_.clear();
  sprite_directory_problem_.clear();
  guard_view_.Bind(project_);
  auto& handler = object_interaction_.entity_coordinator().sprite_handler();
  handler.SetGuardEditing(guard_view_.tagged(), guard_view_.native_jobs());
  if (!guard_view_.sight_supported()) {
    handler.show_guard_sight = false;
    handler.guard_phase = castle_guard::Phase::kStart;
  }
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
  minecart_ride_state_ = {};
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
}

void DungeonCanvasViewer::ResetRoomCompositeOutputs() {
  build_footprints_.reset();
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

void DungeonCanvasViewer::DrawBuildFootprintsControl() {
  const int room_id = current_room_id_;
  if (!project_ || !project_->IsOracleCompatible() || !rooms_ || !rom_ ||
      !object_interaction_enabled_ || IsPreviewingRoomState(room_id) ||
      crumble_floor_view_.rehearsing() ||
      !(room_id == 0x3b || room_id == 0x4a || room_id == 0x4b ||
        room_id == 0x5b || room_id == 0x14d))
    return;
  auto* room = rooms_->TryEnsureRoom(room_id);
  if (!room)
    return;
  bool showing = build_footprints_ && footprint_room_ == room_id &&
                 !build_footprints_->build_sha().empty();
  if (ImGui::Checkbox("Build footprints", &showing)) {
    if (showing) {
      footprint_room_ = room_id;
      build_footprints_ = std::make_unique<DungeonMechanicCollision>();
      build_footprints_->UseFootprints(*project_, *room);
    } else {
      build_footprints_.reset();
    }
  }
  gui::AutoRegisterLastItem("checkbox", "Build footprints");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(
        "Inspect objects added by the saved Build.\n"
        "Shaded cells show art. Outlines alone show collision.\n"
        "Dots mark floor and rings mark other collision.\n"
        "Hold Alt over a cell for details. Click edits the room underneath.");
  if (build_footprints_ && footprint_room_ == room_id) {
    if (!build_footprints_->build_warning().empty()) {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
                             ImGui::GetFontSize() * 16);
      ImGui::TextDisabled("%s", build_footprints_->build_warning().c_str());
      ImGui::PopTextWrapPos();
    } else {
      const auto* fp = build_footprints_->Footprints(*room);
      if (fp) {
        int art_only = 0;
        int col_only = 0;
        int both = 0;
        for (const auto& [idx, cell] : fp->cells) {
          const bool has_art = cell.word >= 0;
          const bool has_col = cell.stamp >= 0;
          if (has_art && has_col) {
            ++both;
          } else if (has_art) {
            ++art_only;
          } else if (has_col) {
            ++col_only;
          }
        }
        ImGui::TextDisabled("Read only · %.8s · %d objects",
                            build_footprints_->build_sha().c_str(), fp->count);
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Cells\nArt only  %d\nCollision only  %d\nBoth  %d",
                            art_only, col_only, both);
      } else {
        ImGui::TextDisabled("Read only  %.8s",
                            build_footprints_->build_sha().c_str());
      }
    }
  }
}

void DungeonCanvasViewer::DrawPlanArtMenuItem(int room_id) {
  const bool enabled = room_id >= 0 && room_id == current_room_id_ &&
                       object_interaction_enabled_ && rooms_ && rom_ &&
                       !IsPreviewingRoomState(room_id) &&
                       !crumble_floor_view_.rehearsing();
  if (ImGui::MenuItem("Plan Art...", nullptr, false, enabled)) {
    art_picker_ = std::make_shared<dungeon_art::Picker>();
    art_picker_->room = room_id;
    art_picker_->request_frame = ImGui::GetFrameCount();
  }
  gui::AutoRegisterLastItem("menuitem", "Plan dungeon art");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Preview Minish Cap art over this room");
}

void DungeonCanvasViewer::DrawDungeonCanvas(int room_id) {
  if (current_room_id_ != room_id)
    CancelRoomRailGestures(minecart_ride_state_);
  if (room_palette_preview_.popup_id &&
      (room_palette_preview_.room_id != room_id ||
       room_palette_preview_.last_frame + 1 < ImGui::GetFrameCount())) {
    CancelRoomPalettePreview();
  }
  current_room_id_ = room_id;
  if (!ValidateRoomCanvasRequest(room_id)) {
    return;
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
      CancelRideTool(minecart_ride_state_);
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
      CancelRideTool(minecart_ride_state_);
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
  if (build_footprints_ &&
      (!active_room || previewing_state || !object_interaction_enabled_ ||
       crumble_floor_view_.rehearsing() || footprint_room_ != room_id ||
       !project_ || !project_->IsOracleCompatible()))
    build_footprints_.reset();
  if (active_room && !previewing_state && object_interaction_enabled_ &&
      !crumble_floor_view_.rehearsing()) {
    // Open at the viewport's popup depth after the tools menu has closed.
    ImGui::PushID(this);
    constexpr auto title = "Dungeon Plan Art";
    if (art_picker_ && art_picker_->request_frame == ImGui::GetFrameCount() &&
        art_picker_->room == room_id) {
      CancelRoomEditGesturesForTool();
      ImGui::OpenPopup(title);
    }
    if (art_picker_ && ImGui::IsPopupOpen(title)) {
      auto* base = PrepareRoomCompositeBitmap(room_id);
      const bool ready = base && base->texture() && base->width() == 512 &&
                         base->height() == 512 && base->data() && base->size();
      auto size = ImGui::GetMainViewport()->WorkSize;
      ImGui::SetNextWindowSize(
          {std::min(1080.f, size.x * .92f), std::min(820.f, size.y * .92f)},
          ImGuiCond_Appearing);
      if (ImGui::BeginPopupModal(title, nullptr,
                                 ImGuiWindowFlags_NoSavedSettings)) {
        if (ready) {
          auto before = dungeon_art::RoomDigest(*base, active_room->blockset(),
                                                active_room->palette(),
                                                current_palette_id_);
          if (art_picker_->request_frame >= 0) {
            art_picker_->request_frame = -1;
            art_picker_->Open(project_, rom_, room_id, before);
          }
          if (art_picker_->room == room_id && art_picker_->owner == rom_ &&
              art_picker_->project_file ==
                  (project_ ? project_->filepath : "") &&
              (!project_ || project_->filepath.empty() ||
               art_picker_->queue == core::ProposalQueueDirectory(*project_))) {
            art_picker_->Draw(*base, before);
          } else {
            ImGui::TextUnformatted(
                "Room or project changed. Return to the original session to "
                "continue.");
            if (ImGui::Button("Discard and close"))
              ImGui::CloseCurrentPopup();
          }
        } else {
          ImGui::TextUnformatted("Waiting for the room preview.");
          if (ImGui::Button("Discard and close"))
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
      }
    } else
      art_picker_.reset();
    ImGui::PopID();
  }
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
    // Draw-list primitives only. The underlying room owns all hit tests.
    if (build_footprints_ && canvas_rt.draw_list) {
      if (const auto* plan = build_footprints_->Footprints(*active_room)) {
        auto* draw = canvas_rt.draw_list;
        const auto origin =
            ImVec2(canvas_rt.canvas_p0.x + canvas_rt.scrolling.x,
                   canvas_rt.canvas_p0.y + canvas_rt.scrolling.y);
        const float step = 8.f * canvas_rt.scale;
        const auto mouse = ImGui::GetMousePos();
        auto ink = gui::GetInfoColor();
        ink.w = .17f;
        const auto fill = ImGui::GetColorU32(ink);
        ink.w = .6f;
        const auto edge = ImGui::GetColorU32(ink);
        const auto floor_color = ImGui::GetColorU32(gui::GetSuccessColor());
        const auto solid_color = ImGui::GetColorU32(gui::GetWarningColor());
        for (const auto& [offset, cell] : plan->cells) {
          const int x = offset % 64, y = offset / 64;
          const ImVec2 lo(origin.x + x * step, origin.y + y * step);
          const ImVec2 hi(lo.x + step, lo.y + step);
          if (cell.word >= 0) {
            draw->AddRectFilled(lo, hi, fill);
            draw->AddRect(lo, hi, edge);
          } else {
            draw->AddRect(lo, hi, solid_color);
          }
          const ImVec2 center(lo.x + step * .5f, lo.y + step * .5f);
          if (cell.stamp == 0)
            draw->AddCircleFilled(center, std::max(1.f, step * .13f),
                                  floor_color);
          else if (cell.stamp > 0)
            draw->AddCircle(center, std::max(1.5f, step * .20f), solid_color);
          if (!canvas_rt.hovered || mouse.x < lo.x || mouse.x >= hi.x ||
              mouse.y < lo.y || mouse.y >= hi.y || ImGui::IsMouseDown(0))
            continue;
          if (ImGui::GetIO().KeyAlt && ImGui::BeginTooltip()) {
            ImGui::Text("Build-only objects at (%d, %d)", x, y);
            if (cell.word >= 0)
              ImGui::Text("Art #%d  $%03X   word $%04X", cell.art_record,
                          cell.art_id, cell.word);
            else
              ImGui::TextUnformatted("No added art");
            if (cell.stamp >= 0)
              ImGui::Text("Collision #%d  $%03X   stamp $%02X",
                          cell.stamp_record, cell.stamp_id, cell.stamp);
            else
              ImGui::TextUnformatted("No added collision");
            ImGui::TextDisabled("Click edits the room underneath");
            ImGui::EndTooltip();
          }
        }
      }
    }
    DrawChangePingOverlay(canvas_rt, *active_room);
    DrawGuardDeleteHold(canvas_rt, room_id);
  }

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
  CancelRideTool(minecart_ride_state_);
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

// Confirmation for a Castle guard delete held by the coordinator. It lives on
// the canvas so Delete key, context menu and inspector deletes are confirmable
// with the Sprites panel closed. Cancel and Confirm both consume the hold.
void DungeonCanvasViewer::DrawGuardDeleteHold(
    const gui::CanvasRuntime& canvas_rt, int room_id) {
  auto& coordinator = object_interaction_.entity_coordinator();
  const auto& hold = coordinator.guard_delete_hold();
  if (!hold || !ImGui::GetCurrentContext()) {
    return;
  }
  if (hold->plan.room_id != room_id) {
    coordinator.CancelGuardDelete();  // never offer another room's delete
    return;
  }
  const std::vector<std::string> lines = hold->lines;  // Confirm resets hold
  const float wrap = std::clamp(canvas_rt.canvas_sz.x - 48.0f, 160.0f, 420.0f);
  ImGui::SetNextWindowPos(
      ImVec2(canvas_rt.canvas_p0.x + 12.0f, canvas_rt.canvas_p0.y + 12.0f),
      ImGuiCond_Always);
  constexpr ImGuiWindowFlags kFlags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNav;
  ImGui::PushID(this);
  if (ImGui::Begin("##GuardDeleteHold", nullptr, kFlags)) {
    ImGui::PushTextWrapPos(wrap);
    ImGui::TextWrapped(ICON_MD_WARNING " Deleting changes Castle guard jobs:");
    for (const auto& line : lines) {
      ImGui::Bullet();
      ImGui::TextWrapped("%s", line.c_str());
    }
    ImGui::PopTextWrapPos();
    const bool can_commit = IsObjectInteractionEnabled() && !header_read_only();
    ImGui::BeginDisabled(!can_commit);
    const bool confirmed = ImGui::SmallButton("Delete anyway");
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool canceled = ImGui::SmallButton("Cancel");
    if (confirmed) {
      (void)coordinator.ConfirmGuardDelete();  // errors reach the status toast
    } else if (canceled) {
      coordinator.CancelGuardDelete();
    }
  }
  ImGui::End();
  ImGui::PopID();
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
  ImVec4 border = theme.dungeon.selection_primary;
  border.w = 0.70f;
  const ImU32 border_color = ImGui::GetColorU32(border);

  ImVec4 fill = theme.dungeon.selection_primary;
  fill.w = 0.14f;
  const ImU32 fill_color = ImGui::GetColorU32(fill);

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

}  // namespace yaze::editor
