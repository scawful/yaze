#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <queue>
#include <set>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/ui/window/bg_sheet_patch_proposal.h"
#include "app/editor/dungeon/ui/window/object_art_fit.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_plane_check.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/pixel_index_command.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/platform/sdl_compat.h"
#include "core/features.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/project.h"
#include "hacks/oracle/dungeon_object_label.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze {
namespace editor {

namespace {

constexpr float kTileGridScale = 4.0f;

void MixFingerprint(uint64_t* fingerprint, uint64_t value) {
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  *fingerprint ^= value;
  *fingerprint *= kFnvPrime;
}

bool PathsReferToSameAsset(const std::filesystem::path& lhs,
                           const std::filesystem::path& rhs) {
  if (lhs == rhs) {
    return true;
  }
  std::error_code error;
  const bool equivalent = std::filesystem::equivalent(lhs, rhs, error);
  return !error && equivalent;
}

}  // namespace

struct ObjectTileEditorPanel::ObjectArt {
  CatalogTileBrowserState browser;
  gui::CatalogArtDragPayload source{};
  std::optional<CatalogAssetPreview> image;
  bool room_colors = true;
  bool compare = false;
  bool overlay_reference = true;
  float reference_opacity = 0.55f;
  std::optional<ObjectArtFit> fit;
  std::vector<uint8_t> proposal;
  std::vector<std::vector<uint8_t>> past, future;
  int width = 0, height = 0;
  uint8_t pen = 1;
  bool drawing = false;
  std::string proposal_origin;
  std::string proposal_layout;
  bool HasProposal() const {
    return !proposal_origin.empty() || !past.empty() || !future.empty();
  }
  int last_x = 0, last_y = 0;
  void Checkpoint() {
    if (past.size() >= 32)
      past.erase(past.begin());
    past.push_back(proposal);
    future.clear();
  }
  void ClearProposal() {
    proposal.clear();
    past.clear();
    future.clear();
    drawing = false;
    proposal_origin.clear();
    proposal_layout.clear();
  }
  std::string error;

  bool VerifySource() {
    // Re-read the backing pages even when the catalog JSON hasn't changed.
    auto fresh =
        ReadCatalogAssetForReview(source.catalog_path, source.source_id);
    if (!fresh.ok() || !image || image->width != fresh->width ||
        image->height != fresh->height || image->bpp != fresh->bpp ||
        image->is_rgba != fresh->is_rgba ||
        image->rgba_source_loaded != fresh->rgba_source_loaded ||
        image->page_ids != fresh->page_ids ||
        image->source_cells != fresh->source_cells ||
        image->palette != fresh->palette ||
        image->indexed_pixels != fresh->indexed_pixels ||
        image->rgba_pixels != fresh->rgba_pixels) {
      error =
          "Source changed or unavailable. Reload the catalog and preview "
          "again. Your draft is still here.";
      return false;
    }
    return true;
  }

  void Pick(gui::CatalogArtDragPayload pick) {
    auto next = ResolveCatalogArtPayload(pick);
    if (!next.ok()) {
      image.reset();
      fit.reset();
      error = std::string(next.status().message());
      return;
    }
    pick.browser_state = nullptr;
    source = pick;
    fit.reset();
    image = std::move(*next);
    compare = false;
    error.clear();
  }
};

bool ObjectTileEditorPanel::HasArtDraft() const {
  return art_ && (art_->image.has_value() || art_->HasProposal());
}

ObjectTileEditorPanel::ObjectTileEditorPanel(gfx::IRenderer* renderer, Rom* rom)
    : renderer_(renderer), rom_(rom) {
  tile_editor_ = std::make_unique<zelda3::ObjectTileEditor>(rom);
  if (auto* bus = ContentRegistry::Context::event_bus()) {
    door_event_sub_id_ = bus->Subscribe<OpenDoorTileEditorRequestEvent>(
        [this](const OpenDoorTileEditorRequestEvent& event) {
          if (event.rooms != nullptr) {
            (void)OpenForDoor(event.room_id, event.door_index, event.rooms);
          }
        });
  }
}

ObjectTileEditorPanel::~ObjectTileEditorPanel() {
  if (door_event_sub_id_ != 0) {
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      bus->Unsubscribe(door_event_sub_id_);
    }
    door_event_sub_id_ = 0;
  }
  ClearRenderedBitmaps();
}

void ObjectTileEditorPanel::ClearRenderedBitmaps() {
  gfx::Arena::Get().RetireBitmap(object_preview_bmp_);
  gfx::Arena::Get().RetireBitmap(tile8_atlas_bmp_);
  gfx::Arena::Get().RetireBitmap(composite_paint_bmp_);
  object_preview_bmp_ = gfx::Bitmap();
  tile8_atlas_bmp_ = gfx::Bitmap();
  composite_paint_bmp_ = gfx::Bitmap();
}

void ObjectTileEditorPanel::ClearActionStatus() {
  action_status_tone_ = ActionStatusTone::kNone;
  action_status_message_.clear();
}

void ObjectTileEditorPanel::SetActionStatus(ActionStatusTone tone,
                                            std::string message) {
  action_status_tone_ = tone;
  action_status_message_ = std::move(message);
}

void ObjectTileEditorPanel::ResetTransientState() {
  art_.reset();
  selected_cell_index_ = -1;
  selected_source_tile_ = -1;
  source_attributes_ = 0;
  add_tile_x_ = 0;
  add_tile_y_ = 0;
  custom_baseline_.reset();
  preview_dirty_ = true;
  atlas_dirty_ = true;
  composite_dirty_ = true;
  room_graphics_revision_ = 0;
  stroke_active_ = false;
  last_paint_pixel_ = {-1, -1};
  stroke_masks_.clear();
  stroke_working_sheets_.clear();
  pre_stroke_room_overrides_.clear();
  show_shared_confirm_ = false;
  shared_object_count_ = 0;
  pending_shared_confirmation_.reset();
  shared_tile_data_usage_override_ = -1;
  source_impact_display_cache_key_.reset();
  source_impact_display_cache_result_.reset();
  source_impact_display_cache_summary_.clear();
  ClearActionStatus();
  ClearRenderedBitmaps();
}

absl::Status ObjectTileEditorPanel::OpenForObject(int16_t object_id,
                                                  int room_id,
                                                  DungeonRoomStore* rooms) {
  return OpenForObject(object_id, room_id, rooms, current_palette_group_);
}

absl::Status ObjectTileEditorPanel::OpenForObject(
    int16_t object_id, int room_id, DungeonRoomStore* rooms,
    const gfx::PaletteGroup& palette_group) {
  if (!zelda3::ObjectTileEditor::IsEditableStandardObject(object_id)) {
    return absl::UnimplementedError(
        "Tile editing is not yet supported for this object layout");
  }
  if (rooms == nullptr) {
    return absl::InvalidArgumentError(
        "A dungeon room store is required to edit object tiles");
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return absl::OutOfRangeError("Dungeon room id is outside the room store");
  }
  if (is_open_ && HasUnappliedChanges()) {
    return absl::FailedPreconditionError(
        "Apply, revert, or close the current Object Tile Editor session "
        "before opening another object");
  }

  auto& room = (*rooms)[room_id];
  auto layout_or = tile_editor_->CaptureObjectLayoutForEditor(object_id, room,
                                                              palette_group);
  if (!layout_or.ok()) {
    return layout_or.status();
  }

  // Do not disturb a live editor session until every fail-closed capture check
  // has passed. In particular, a bad selection must not discard unsaved edits.
  is_door_session_ = false;
  current_door_index_ = 0;
  current_door_.reset();
  active_door_room_ = nullptr;
  composite_context_.reset();
  edit_mode_ = EditMode::kTileComposition;
  paint_undo_manager_.Clear();
  current_object_id_ = object_id;
  current_room_id_ = room_id;
  rooms_ = rooms;
  current_palette_group_ = palette_group;
  current_layout_ = std::move(*layout_or);
  ResetTransientState();
  SyncPaintStateWithRoom(room);
  is_open_ = true;
  SelectFirstCellIfAvailable();
  return absl::OkStatus();
}

absl::Status ObjectTileEditorPanel::OpenForCustomObject(
    int16_t object_id, int subtype, int room_id, DungeonRoomStore* rooms) {
  return OpenForCustomObject(object_id, subtype, room_id, rooms,
                             current_palette_group_);
}

absl::Status ObjectTileEditorPanel::OpenForCustomObject(
    int16_t object_id, int subtype, int room_id, DungeonRoomStore* rooms,
    const gfx::PaletteGroup& palette_group) {
  if (rooms == nullptr) {
    return absl::InvalidArgumentError(
        "A dungeon room store is required to edit custom object tiles");
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return absl::OutOfRangeError("Dungeon room id is outside the room store");
  }
  if (!core::FeatureFlags::get().kEnableCustomObjects) {
    return absl::FailedPreconditionError(
        "Custom Objects is disabled for the current project");
  }
  if (rooms->GetIfLoaded(room_id) == nullptr) {
    return absl::FailedPreconditionError(
        "Load the current dungeon room before editing custom object graphics");
  }
  if (is_open_ && HasUnappliedChanges()) {
    return absl::FailedPreconditionError(
        "Apply, revert, or explicitly discard the current Object Tile Editor "
        "session before opening another custom object");
  }

  auto layout_or = tile_editor_->LoadCustomObjectLayout(object_id, subtype);
  if (!layout_or.ok()) {
    return layout_or.status();
  }

  is_door_session_ = false;
  current_door_index_ = 0;
  current_door_.reset();
  active_door_room_ = nullptr;
  composite_context_.reset();
  edit_mode_ = EditMode::kTileComposition;
  paint_undo_manager_.Clear();
  current_object_id_ = object_id;
  current_room_id_ = room_id;
  rooms_ = rooms;
  current_palette_group_ = palette_group;
  current_layout_ = std::move(*layout_or);
  ResetTransientState();
  SyncPaintStateWithRoom(rooms->GetIfLoaded(room_id) != nullptr
                             ? *rooms->GetIfLoaded(room_id)
                             : (*rooms)[room_id]);
  SnapshotCustomBaseline();
  is_open_ = true;
  SelectFirstCellIfAvailable();
  return absl::OkStatus();
}

absl::Status ObjectTileEditorPanel::OpenForDoor(int room_id, size_t door_index,
                                                DungeonRoomStore* rooms) {
  if (rooms == nullptr) {
    return absl::InvalidArgumentError(
        "A dungeon room store is required to edit door tiles");
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms->size())) {
    return absl::OutOfRangeError("Dungeon room id is outside the room store");
  }
  rooms_ = rooms;
  auto* room = rooms->TryEnsureRoom(room_id);
  if (room == nullptr) {
    return absl::FailedPreconditionError("Room could not be loaded");
  }
  if (room->GetDoors().empty()) {
    room->LoadDoors();
  }
  if (!room->rendered_palette().empty() &&
      room->rendered_palette().size() >= 128) {
    return OpenForDoor(room_id, door_index, *room);
  }
  room->LoadRoomGraphics();
  room->RenderRoomGraphics();
  return OpenForDoor(room_id, door_index, *room);
}

absl::Status ObjectTileEditorPanel::OpenForDoor(int room_id, size_t door_index,
                                                const zelda3::Room& room) {
  if (is_open_ && HasUnappliedChanges()) {
    return absl::FailedPreconditionError(
        "Apply, revert, or close the current Object Tile Editor session "
        "before opening a door");
  }
  const auto& doors = room.GetDoors();
  if (door_index >= doors.size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Door index %zu is out of range (%zu doors in room 0x%03X)", door_index,
        doors.size(), room_id));
  }
  const auto& door = doors[door_index];
  auto ctx_or =
      MakeDungeonDoorGraphicsEditContext(room, door, room.game_data());
  if (!ctx_or.ok()) {
    return ctx_or.status();
  }

  zelda3::ObjectTileLayout door_layout;
  door_layout.object_id = static_cast<int16_t>(door.type);
  const auto [origin_tx, origin_ty] = door.GetTileCoords();
  door_layout.origin_tile_x = origin_tx;
  door_layout.origin_tile_y = origin_ty;
  door_layout.bounds_width = std::max(1, ctx_or->pattern_width / 8);
  door_layout.bounds_height = std::max(1, ctx_or->pattern_height / 8);

  const auto blocks = room.blocks();
  auto find_slot_for_sheet = [&blocks](uint16_t sheet_id) -> int {
    for (int s = 0; s < 8; ++s) {
      if (blocks[static_cast<size_t>(s)] == sheet_id) {
        return s;
      }
    }
    return 0;
  };
  for (size_t i = 0; i < ctx_or->pattern_cells.size(); ++i) {
    const auto& pc = ctx_or->pattern_cells[i];
    if (pc.target >= ctx_or->targets.size()) {
      continue;
    }
    const auto& target = ctx_or->targets[pc.target];
    const int slot = find_slot_for_sheet(target.sheet_id);
    const uint16_t tile_id =
        static_cast<uint16_t>(slot * 64 + target.tile_index);
    uint8_t pal_row = 2;
    if (target.writable_palette.has_value()) {
      pal_row = target.writable_palette->row;
    } else if (const size_t pos = target.label.find("row ");
               pos != std::string::npos && pos + 4 < target.label.size() &&
               target.label[pos + 4] >= '0' && target.label[pos + 4] <= '7') {
      pal_row = static_cast<uint8_t>(target.label[pos + 4] - '0');
    }
    gfx::TileInfo tile_info(tile_id, pal_row, pc.vflip, pc.hflip, false);
    zelda3::ObjectTileLayout::Cell cell;
    cell.rel_x = pc.x;
    cell.rel_y = pc.y;
    cell.tile_info = tile_info;
    cell.original_word = gfx::TileInfoToWord(tile_info);
    cell.write_index = static_cast<int>(i);
    door_layout.cells.push_back(cell);
  }

  is_door_session_ = true;
  current_door_index_ = door_index;
  current_door_ = door;
  active_door_room_ = &room;
  current_room_id_ = room_id;
  current_object_id_ = static_cast<int16_t>(door.type);
  current_layout_ = std::move(door_layout);
  composite_context_ = std::move(*ctx_or);
  active_paint_target_ = 0;
  edit_mode_ = EditMode::kCompositePixelPaint;
  paint_undo_manager_.Clear();
  ResetTransientState();
  SyncPaintStateWithRoom(room);
  is_open_ = true;
  SelectFirstCellIfAvailable();
  return absl::OkStatus();
}

void ObjectTileEditorPanel::Close() {
  is_open_ = false;
  is_door_session_ = false;
  current_door_index_ = 0;
  current_door_.reset();
  active_door_room_ = nullptr;
  composite_context_.reset();
  edit_mode_ = EditMode::kTileComposition;
  paint_undo_manager_.Clear();
  current_layout_ = {};
  current_room_id_ = -1;
  current_object_id_ = -1;
  rooms_ = nullptr;
  ResetTransientState();
}

void ObjectTileEditorPanel::OnClose() {
  // Hiding a modified editor window must not silently throw away tile edits.
  // The session remains available when the workspace window is reopened; the
  // explicit action-bar close remains the user's discard action.
  if (!HasUnappliedChanges()) {
    Close();
  }
}

void ObjectTileEditorPanel::SetCurrentPaletteGroup(
    const gfx::PaletteGroup& group) {
  current_palette_group_ = group;
  preview_dirty_ = true;
  atlas_dirty_ = true;
}

void ObjectTileEditorPanel::SetCurrentPaletteGroupForRoom(
    int room_id, const gfx::PaletteGroup& group) {
  if (is_open_ && current_room_id_ != room_id) {
    return;
  }
  SetCurrentPaletteGroup(group);
}

std::string ObjectTileEditorPanel::BuildWindowTitle() const {
  if (is_door_session_ && current_door_.has_value()) {
    return absl::StrFormat(ICON_MD_DOOR_FRONT " Door #%zu - %s (%s)",
                           current_door_index_, current_door_->GetTypeName(),
                           current_door_->GetDirectionName());
  }
  if (current_layout_.is_custom && !current_layout_.custom_filename.empty()) {
    return absl::StrFormat(ICON_MD_GRID_ON " Custom 0x%03X:%02X - %s",
                           current_object_id_, current_layout_.custom_subtype,
                           current_layout_.custom_filename.c_str());
  }

  if (current_object_id_ == 0x11C && rom_ &&
      zelda3::oracle::IsEditableOracleRom(
          ContentRegistry::Context::current_project(), *rom_)) {
    return "Minish pot ($11C)";
  }
  return absl::StrFormat(ICON_MD_GRID_ON " Object 0x%03X - %s",
                         current_object_id_,
                         zelda3::GetObjectName(current_object_id_).c_str());
}

void ObjectTileEditorPanel::SelectFirstCellIfAvailable() {
  if (current_layout_.cells.empty()) {
    selected_cell_index_ = -1;
    selected_source_tile_ = -1;
    SyncSourceAttributesFromSelectedCell();
    return;
  }

  selected_cell_index_ = 0;
  SyncSourceSelectionFromSelectedCell();
}

absl::Status ObjectTileEditorPanel::AddFirstTileToEmptyCustomLayout() {
  if (!is_open_ || !current_layout_.is_custom) {
    return absl::FailedPreconditionError(
        "Only an open custom-object session can add its first tile");
  }
  if (!current_layout_.cells.empty()) {
    return absl::FailedPreconditionError(
        "The custom-object layout already contains tiles");
  }

  return AppendCustomCell(
      /*rel_x=*/0, /*rel_y=*/0,
      gfx::TileInfo(/*id=*/0, /*palette=*/2, false, false, false));
}

absl::Status ObjectTileEditorPanel::AddCustomTileAt(int rel_x, int rel_y) {
  if (!is_open_ || !current_layout_.is_custom) {
    return absl::FailedPreconditionError(
        "Only an open custom-object session can add tiles; standard object "
        "shapes are fixed");
  }
  if (rel_x < 0 || rel_x >= kCustomObjectBufferTiles || rel_y < 0 ||
      rel_y >= kCustomObjectBufferTiles) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile (%d, %d) is outside the %dx%d custom-object buffer; X and Y "
        "must be 0-%d",
        rel_x, rel_y, kCustomObjectBufferTiles, kCustomObjectBufferTiles,
        kCustomObjectBufferTiles - 1));
  }
  for (int index = 0; index < static_cast<int>(current_layout_.cells.size());
       ++index) {
    const auto& cell = current_layout_.cells[index];
    if (cell.rel_x == rel_x && cell.rel_y == rel_y) {
      selected_cell_index_ = index;
      SyncSourceSelectionFromSelectedCell();
      return absl::OkStatus();
    }
  }
  if (selected_source_tile_ < 0) {
    return absl::FailedPreconditionError(
        "Select a source tile before adding a custom-object tile");
  }

  const uint16_t word = static_cast<uint16_t>((source_attributes_ & 0xE000) |
                                              ((source_palette_ & 0x07) << 10) |
                                              (selected_source_tile_ & 0x3FF));
  return AppendCustomCell(rel_x, rel_y, gfx::WordToTileInfo(word));
}

absl::Status ObjectTileEditorPanel::AppendCustomCell(int rel_x, int rel_y,
                                                     gfx::TileInfo tile_info) {
  // Validate the complete candidate with the publication codec before the
  // live layout changes, so a rejected tile leaves the session untouched.
  zelda3::CustomObject candidate;
  candidate.tiles.reserve(current_layout_.cells.size() + 1);
  for (const auto& cell : current_layout_.cells) {
    candidate.tiles.push_back(
        {cell.rel_x, cell.rel_y, gfx::TileInfoToWord(cell.tile_info)});
  }
  candidate.tiles.push_back({rel_x, rel_y, gfx::TileInfoToWord(tile_info)});
  const auto encoded_or = zelda3::EncodeCustomObjectBinary(candidate);
  if (!encoded_or.ok()) {
    return encoded_or.status();
  }

  const int new_index = static_cast<int>(current_layout_.cells.size());
  zelda3::ObjectTileLayout::Cell cell;
  cell.rel_x = rel_x;
  cell.rel_y = rel_y;
  cell.tile_info = tile_info;
  cell.original_word = 0;
  cell.write_index = new_index;
  cell.modified = true;
  current_layout_.cells.push_back(cell);

  const auto bounds = candidate.GetBoundingBox();
  current_layout_.bounds_width = bounds.max_x + 1;
  current_layout_.bounds_height = bounds.max_y + 1;
  selected_cell_index_ = new_index;
  SyncSourceSelectionFromSelectedCell();
  preview_dirty_ = true;
  atlas_dirty_ = true;
  DiscardSourceImpactConfirmation();
  ClearActionStatus();
  return absl::OkStatus();
}

absl::Status ObjectTileEditorPanel::MoveSelectedCustomTileTo(int rel_x,
                                                             int rel_y) {
  if (!is_open_ || !current_layout_.is_custom) {
    return absl::FailedPreconditionError(
        "Only an open custom-object session can move tiles; standard object "
        "shapes are fixed");
  }
  if (selected_cell_index_ < 0 ||
      selected_cell_index_ >= static_cast<int>(current_layout_.cells.size())) {
    return absl::FailedPreconditionError(
        "Select a custom-object tile before moving it");
  }
  if (rel_x < 0 || rel_x >= kCustomObjectBufferTiles || rel_y < 0 ||
      rel_y >= kCustomObjectBufferTiles) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile (%d, %d) is outside the %dx%d custom-object buffer; X and Y "
        "must be 0-%d",
        rel_x, rel_y, kCustomObjectBufferTiles, kCustomObjectBufferTiles,
        kCustomObjectBufferTiles - 1));
  }
  const auto& selected = current_layout_.cells[selected_cell_index_];
  if (selected.rel_x == rel_x && selected.rel_y == rel_y) {
    return absl::OkStatus();
  }
  for (const auto& cell : current_layout_.cells) {
    if (cell.rel_x == rel_x && cell.rel_y == rel_y) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Tile (%d, %d) is already occupied; move the selected tile to an "
          "empty position",
          rel_x, rel_y));
    }
  }

  // Validate the complete candidate with the publication codec before the
  // live layout changes, so a rejected move leaves the session untouched.
  zelda3::CustomObject candidate;
  candidate.tiles.reserve(current_layout_.cells.size());
  for (int index = 0; index < static_cast<int>(current_layout_.cells.size());
       ++index) {
    const auto& cell = current_layout_.cells[index];
    const bool is_selected = index == selected_cell_index_;
    candidate.tiles.push_back({is_selected ? rel_x : cell.rel_x,
                               is_selected ? rel_y : cell.rel_y,
                               gfx::TileInfoToWord(cell.tile_info)});
  }
  const auto encoded_or = zelda3::EncodeCustomObjectBinary(candidate);
  if (!encoded_or.ok()) {
    return encoded_or.status();
  }

  auto& cell = current_layout_.cells[selected_cell_index_];
  cell.rel_x = rel_x;
  cell.rel_y = rel_y;
  cell.modified = true;

  const auto bounds = candidate.GetBoundingBox();
  current_layout_.bounds_width = bounds.max_x + 1;
  current_layout_.bounds_height = bounds.max_y + 1;
  // Moving geometry does not replace the user's current source brush.
  preview_dirty_ = true;
  DiscardSourceImpactConfirmation();
  ClearActionStatus();
  return absl::OkStatus();
}

void ObjectTileEditorPanel::DiscardSourceImpactConfirmation() {
  show_shared_confirm_ = false;
  shared_object_count_ = 0;
  pending_shared_confirmation_.reset();
  source_impact_display_cache_key_.reset();
  source_impact_display_cache_result_.reset();
  source_impact_display_cache_summary_.clear();
}

void ObjectTileEditorPanel::SnapshotCustomBaseline() {
  if (!current_layout_.is_custom) {
    custom_baseline_.reset();
    return;
  }
  custom_baseline_ =
      CustomLayoutBaseline{current_layout_.cells, current_layout_.bounds_width,
                           current_layout_.bounds_height};
}

void ObjectTileEditorPanel::RevertCurrentLayout() {
  if (current_layout_.is_custom && custom_baseline_.has_value()) {
    current_layout_.cells = custom_baseline_->cells;
    current_layout_.bounds_width = custom_baseline_->bounds_width;
    current_layout_.bounds_height = custom_baseline_->bounds_height;
    if (selected_cell_index_ >=
        static_cast<int>(current_layout_.cells.size())) {
      SelectFirstCellIfAvailable();
    } else {
      SyncSourceSelectionFromSelectedCell();
    }
    DiscardSourceImpactConfirmation();
  } else {
    current_layout_.RevertAll();
    SyncSourceSelectionFromSelectedCell();
  }
  preview_dirty_ = true;
  ClearActionStatus();
}

absl::StatusOr<ObjectTileEditorPanel::SourceImpactSnapshot>
ObjectTileEditorPanel::AnalyzeSourceImpactSnapshot() const {
  if (shared_tile_data_usage_override_ >= 0) {
    uint64_t fingerprint = 1469598103934665603ULL;
    MixFingerprint(&fingerprint,
                   static_cast<uint64_t>(shared_tile_data_usage_override_));
    return SourceImpactSnapshot{shared_tile_data_usage_override_, fingerprint};
  }

  if (current_layout_.is_custom) {
    if (current_layout_.custom_resolved_path.empty()) {
      return absl::FailedPreconditionError(
          "Custom object source-impact analysis requires its resolved asset "
          "path");
    }

    auto& manager = zelda3::CustomObjectManager::Get();
    uint64_t fingerprint = 1469598103934665603ULL;
    MixFingerprint(&fingerprint, manager.asset_generation());
    int consumer_count = 0;
    std::vector<int> mapped_object_ids(
        zelda3::CustomObjectManager::RuntimeObjectIds().begin(),
        zelda3::CustomObjectManager::RuntimeObjectIds().end());
    const auto manager_state = manager.SnapshotState();
    for (const auto& mapping : manager_state.custom_file_map) {
      const int object_id = mapping.first;
      if (std::find(mapped_object_ids.begin(), mapped_object_ids.end(),
                    object_id) == mapped_object_ids.end()) {
        mapped_object_ids.push_back(object_id);
      }
    }
    std::sort(mapped_object_ids.begin(), mapped_object_ids.end());

    for (const int object_id : mapped_object_ids) {
      const int subtype_count = manager.GetSubtypeCount(object_id);
      for (int subtype = 0; subtype < subtype_count; ++subtype) {
        const std::string filename =
            manager.ResolveFilename(object_id, subtype);
        if (filename.empty()) {
          continue;
        }
        auto resolved_or = zelda3::ResolveCustomObjectAssetPath(
            manager.GetBasePath(), filename);
        if (!resolved_or.ok()) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Could not resolve custom runtime slot 0x%02X:%02X: %s",
              object_id, subtype, resolved_or.status().message()));
        }
        if (!PathsReferToSameAsset(*resolved_or,
                                   current_layout_.custom_resolved_path)) {
          continue;
        }
        ++consumer_count;
        MixFingerprint(&fingerprint, static_cast<uint16_t>(object_id));
        MixFingerprint(&fingerprint, static_cast<uint16_t>(subtype));
      }
    }
    if (consumer_count == 0) {
      return absl::AbortedError(
          "Custom object mapping or project folder changed after this asset "
          "was opened; edits were kept");
    }
    return SourceImpactSnapshot{consumer_count, fingerprint};
  }
  if (current_object_id_ < 0 ||
      current_layout_.object_id != current_object_id_) {
    return absl::FailedPreconditionError(
        "No matching standard object is selected for source-impact analysis");
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return absl::FailedPreconditionError(
        "A loaded ROM is required for source-impact analysis");
  }

  auto impact_or =
      tile_editor_->AnalyzeStandardTileSourceImpact(current_layout_);
  if (!impact_or.ok()) {
    return impact_or.status();
  }

  uint64_t fingerprint = 1469598103934665603ULL;
  MixFingerprint(&fingerprint, impact_or->affected_objects.size());
  std::string summary;
  if (!impact_or->affected_objects.empty()) {
    summary += "Objects:";
    size_t shown = 0;
    for (const auto& entry : impact_or->affected_objects) {
      if (shown < 8) {
        summary += absl::StrFormat(" $%03X", entry.object_id);
      }
      ++shown;
    }
    if (shown > 8) {
      summary += absl::StrFormat(" (+%zu more)", shown - 8);
    }
  }
  for (const auto& entry : impact_or->affected_objects) {
    MixFingerprint(&fingerprint, 0xA11EC7EDULL);
    MixFingerprint(&fingerprint, static_cast<uint16_t>(entry.object_id));
    MixFingerprint(&fingerprint, entry.overlapping_ranges.size());
    for (const auto& range : entry.overlapping_ranges) {
      MixFingerprint(&fingerprint, range.begin);
      MixFingerprint(&fingerprint, range.end);
    }
  }
  MixFingerprint(&fingerprint, impact_or->runtime_consumers.size());
  if (!impact_or->runtime_consumers.empty()) {
    if (!summary.empty()) {
      summary += "\n";
    }
    summary += "Runtime:";
  }
  for (const auto& entry : impact_or->runtime_consumers) {
    MixFingerprint(&fingerprint, 0x52754E71ULL);
    MixFingerprint(&fingerprint, static_cast<uint64_t>(entry.consumer));
    switch (entry.consumer) {
      case zelda3::ObjectTileRuntimeConsumer::kLightableTorchDraw:
        summary += " Lightable torch draw ($150);";
        break;
      case zelda3::ObjectTileRuntimeConsumer::kTorchLightingChange:
        summary += " Torch lighting change;";
        break;
    }
    MixFingerprint(&fingerprint, entry.overlapping_ranges.size());
    for (const auto& range : entry.overlapping_ranges) {
      MixFingerprint(&fingerprint, range.begin);
      MixFingerprint(&fingerprint, range.end);
    }
  }
  return SourceImpactSnapshot{static_cast<int>(impact_or->consumer_count()),
                              fingerprint, std::move(summary)};
}

std::string ObjectTileEditorPanel::BuildSourceImpactSummary() const {
  auto snapshot_or = AnalyzeSourceImpactSnapshot();
  if (!snapshot_or.ok()) {
    return {};
  }
  return snapshot_or->summary;
}

std::string ObjectTileEditorPanel::BuildWallProfileRequestText() const {
  std::string note = absl::StrFormat(
      "Dungeon room $%03X object $%03X uses compiled wall profile #%u "
      "(read-only in Edit Object).\n"
      "Update Dungeons/Data/wall_profiles/ rather than generic ROM tables.\n",
      current_room_id_, current_object_id_, current_layout_.wall_profile_id);
  for (const auto& cell : current_layout_.cells) {
    note += absl::StrFormat(
        "(%d,%d) word $%04X (tile $%03X pal %u%s%s%s)\n", cell.rel_x,
        cell.rel_y, gfx::TileInfoToWord(cell.tile_info), cell.tile_info.id_,
        cell.tile_info.palette_, cell.tile_info.horizontal_mirror_ ? " H" : "",
        cell.tile_info.vertical_mirror_ ? " V" : "",
        cell.tile_info.over_ ? " P" : "");
  }
  return note;
}

absl::StatusOr<int> ObjectTileEditorPanel::GetSharedTileDataUsageCount() const {
  auto snapshot_or = AnalyzeSourceImpactSnapshot();
  if (!snapshot_or.ok()) {
    return snapshot_or.status();
  }
  return snapshot_or->consumer_count;
}

uint64_t ObjectTileEditorPanel::BuildSourceImpactProvenanceFingerprint() const {
  uint64_t fingerprint = 1469598103934665603ULL;
  MixFingerprint(&fingerprint,
                 static_cast<uint16_t>(current_layout_.object_id));
  MixFingerprint(&fingerprint,
                 static_cast<uint32_t>(current_layout_.tile_data_address));
  MixFingerprint(&fingerprint, current_layout_.is_custom ? 1 : 0);
  if (current_layout_.is_custom) {
    MixFingerprint(&fingerprint,
                   static_cast<uint32_t>(current_layout_.custom_subtype));
    MixFingerprint(&fingerprint,
                   zelda3::CustomObjectManager::Get().asset_generation());
    for (const unsigned char character :
         current_layout_.custom_resolved_path.generic_string()) {
      MixFingerprint(&fingerprint, character);
    }
  }
  MixFingerprint(&fingerprint,
                 static_cast<uint32_t>(current_layout_.bounds_width));
  MixFingerprint(&fingerprint,
                 static_cast<uint32_t>(current_layout_.bounds_height));
  MixFingerprint(&fingerprint, current_layout_.cells.size());
  for (const auto& cell : current_layout_.cells) {
    MixFingerprint(&fingerprint, static_cast<uint32_t>(cell.rel_x));
    MixFingerprint(&fingerprint, static_cast<uint32_t>(cell.rel_y));
    MixFingerprint(&fingerprint, cell.original_word);
    MixFingerprint(&fingerprint, cell.source_ref.has_value() ? 1 : 0);
    if (cell.source_ref.has_value()) {
      MixFingerprint(&fingerprint, cell.source_ref->span_index);
      MixFingerprint(&fingerprint, cell.source_ref->word_index);
    }
  }
  MixFingerprint(&fingerprint,
                 current_layout_.source_provenance.has_value() ? 1 : 0);
  if (current_layout_.source_provenance.has_value()) {
    const auto& provenance = *current_layout_.source_provenance;
    MixFingerprint(&fingerprint, static_cast<uint16_t>(provenance.object_id));
    MixFingerprint(&fingerprint, provenance.descriptor_pc_address);
    MixFingerprint(&fingerprint, provenance.expected_descriptor_word);
    MixFingerprint(&fingerprint, provenance.spans.size());
    for (const auto& span : provenance.spans) {
      MixFingerprint(&fingerprint, span.pc_address);
      MixFingerprint(&fingerprint, span.expected_words.size());
      for (const uint16_t word : span.expected_words) {
        MixFingerprint(&fingerprint, word);
      }
    }
  }
  return fingerprint;
}

absl::StatusOr<int>
ObjectTileEditorPanel::GetDisplayedSharedTileDataUsageCount() {
  const SourceImpactDisplayCacheKey key{
      current_object_id_, BuildSourceImpactProvenanceFingerprint(),
      rom_ != nullptr ? rom_->object_tile_revision() : 0};
  if (source_impact_display_cache_key_ == key &&
      source_impact_display_cache_result_.has_value()) {
    return *source_impact_display_cache_result_;
  }

  source_impact_display_cache_key_ = key;
  auto snapshot_or = AnalyzeSourceImpactSnapshot();
  if (!snapshot_or.ok()) {
    source_impact_display_cache_result_ = snapshot_or.status();
    source_impact_display_cache_summary_.clear();
  } else {
    source_impact_display_cache_result_ = snapshot_or->consumer_count;
    source_impact_display_cache_summary_ = snapshot_or->summary;
  }
  return *source_impact_display_cache_result_;
}

absl::StatusOr<bool> ObjectTileEditorPanel::HasSharedTileDataConflict() const {
  auto usage_count_or = GetSharedTileDataUsageCount();
  if (!usage_count_or.ok()) {
    return usage_count_or.status();
  }
  return *usage_count_or > 1;
}

const zelda3::Room* ObjectTileEditorPanel::GetActiveRoom() const {
  if (rooms_ != nullptr) {
    if (const auto* r = rooms_->GetIfLoaded(current_room_id_)) {
      return r;
    }
  }
  return active_door_room_;
}

zelda3::Room* ObjectTileEditorPanel::GetMutableActiveRoom() {
  if (rooms_ != nullptr) {
    return rooms_->GetIfLoaded(current_room_id_);
  }
  return nullptr;
}

bool ObjectTileEditorPanel::HasRenderableRoomContext() const {
  return GetActiveRoom() != nullptr && !current_layout_.cells.empty();
}

void ObjectTileEditorPanel::RefreshRenderedViewsFromCurrentRoom() {
  preview_dirty_ = true;
  atlas_dirty_ = true;
  composite_dirty_ = true;

  if (!HasRenderableRoomContext()) {
    return;
  }

  RenderObjectPreview();
  RenderTile8Atlas();
}

void ObjectTileEditorPanel::Draw(bool* p_open) {
  if (!is_open_) {
    if (p_open != nullptr) {
      *p_open = false;
    }
    return;
  }
  if (p_open != nullptr && !*p_open) {
    return;
  }

  const auto* room = GetActiveRoom();
  const uint64_t graphics_revision =
      room != nullptr ? room->graphics_revision() : 0;
  if (graphics_revision != room_graphics_revision_) {
    room_graphics_revision_ = graphics_revision;
    preview_dirty_ = true;
    atlas_dirty_ = true;
    composite_dirty_ = true;
  }

  const std::string session_title = BuildWindowTitle();
  ImGui::TextUnformatted(session_title.c_str());
  if (current_layout_.is_wall_profile_override) {
    ImGui::TextDisabled("Room 0x%03X · Wall profile #%u (read-only tiles)",
                        current_room_id_, current_layout_.wall_profile_id);
  } else {
    ImGui::TextDisabled(tr("Room 0x%03X"), current_room_id_);
  }
  ImGui::SameLine();

  auto draw_mode_button = [&](const char* label, EditMode mode) {
    const bool active = (edit_mode_ == mode);
    std::optional<gui::StyleColorGuard> btn_col;
    if (active) {
      btn_col.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (ImGui::SmallButton(label) && !active) {
      edit_mode_ = mode;
      composite_dirty_ = true;
    }
  };
  draw_mode_button("Tiles", EditMode::kTileComposition);
  ImGui::SameLine();
  draw_mode_button(art_ && art_->HasProposal() ? "Pixels *" : "Pixels",
                   EditMode::kCompositePixelPaint);
  if (!is_door_session_) {
    ImGui::SameLine();
    draw_mode_button(art_ && art_->image ? "Plan Art *" : "Plan Art",
                     EditMode::kPlanArt);
  }
  ImGui::Separator();

  if (edit_mode_ == EditMode::kPlanArt) {
    DrawObjectArt();
    ImGui::Separator();
    DrawActionBar(p_open);
    return;
  }

  if (edit_mode_ == EditMode::kCompositePixelPaint) {
    if (!EnsureCompositeContext()) {
      ImGui::TextWrapped("This object has no editable source tiles.");
      ImGui::Separator();
      DrawActionBar(p_open);
      return;
    }
    if (!is_door_session_ && HasPendingTileWrites()) {
      ImGui::TextWrapped(
          "Pending tile changes in Tiles. Apply or revert them before "
          "painting pixels so strokes target the committed tiles.");
      if (ImGui::SmallButton("Back to Tiles")) {
        edit_mode_ = EditMode::kTileComposition;
      }
      ImGui::Separator();
      DrawActionBar(p_open);
      return;
    }
    const auto restriction = PaintRestriction(*composite_context_);
    if (!restriction.empty() || (art_ && art_->HasProposal())) {
      DrawPixelProposal(*composite_context_, restriction);
      ImGui::Separator();
      DrawActionBar(p_open);
      return;
    }
    if (!CanSavePaint(*composite_context_)) {
      ImGui::TextWrapped(
          "Painting requires the original room sheet in the active graphics "
          "session. Remapped sheets and local previews are read-only.");
      ImGui::Separator();
      DrawActionBar(p_open);
      return;
    }
    DrawCompositePixelPaint();
    ImGui::Separator();
    DrawActionBar(p_open);
    HandleKeyboardShortcuts(p_open);
    return;
  }

  if (current_layout_.cells.empty()) {
    if (!current_layout_.is_custom) {
      if (p_open != nullptr) {
        *p_open = false;
      }
      return;
    }
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                       ICON_MD_VISIBILITY_OFF " Empty runtime asset");
    ImGui::TextWrapped(
        "%s", tr("This fixed slot intentionally draws nothing. Add its first "
                 "tile to begin a graphics override."));
    if (ImGui::Button(ICON_MD_ADD " Add First Tile")) {
      const absl::Status status = AddFirstTileToEmptyCustomLayout();
      if (!status.ok()) {
        SetActionStatus(ActionStatusTone::kError,
                        std::string(status.message()));
      }
    }
    ImGui::Separator();
    DrawActionBar(p_open);
    return;
  }

  // Two-column layout: tile grid + source sheet
  if (ImGui::BeginTable(
          "##TileEditorLayout", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn("Tile Grid", ImGuiTableColumnFlags_WidthFixed,
                            280.0f);
    ImGui::TableSetupColumn("Source Sheet", ImGuiTableColumnFlags_WidthStretch);

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    DrawTileGrid();

    ImGui::TableNextColumn();
    DrawSourceSheet();

    ImGui::EndTable();
  }

  ImGui::Separator();
  DrawTileProperties();
  ImGui::Separator();
  DrawActionBar(p_open);

  HandleKeyboardShortcuts(p_open);

  // Shared ROM data or project source-asset confirmation modal.
  const char* shared_popup_title =
      current_layout_.is_custom
          ? "Shared Custom Asset###SharedTileDataGlobalEdit"
          : "Shared Tile Data (Global Edit)###SharedTileDataGlobalEdit";
  if (show_shared_confirm_) {
    ImGui::OpenPopup(shared_popup_title);
    show_shared_confirm_ = false;
  }
  if (ImGui::BeginPopupModal(shared_popup_title, nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    if (current_layout_.is_custom) {
      ImGui::Text(tr("This source asset is used by %d runtime slots."),
                  shared_object_count_);
      ImGui::Text(tr("Publishing will update all of those slots."));
      ImGui::TextWrapped(
          tr("This project source-asset edit is not covered by Dungeon Editor "
             "Ctrl+Z."));
    } else {
      ImGui::Text(tr("This tile data is shared by %d consumers."),
                  shared_object_count_);
      ImGui::Text(tr("Changes will affect all of them."));
      ImGui::TextWrapped(
          tr("This shared tile edit is not covered by Dungeon Editor Ctrl+Z."));
    }
    ImGui::Spacing();
    const char* apply_label =
        (current_layout_.is_custom || current_layout_.pattern_source)
            ? tr("Publish Shared Asset")
            : tr("Apply Global Edit");
    if (ImGui::Button(apply_label, ImVec2(170, 0))) {
      ApplyChanges(/*confirm_shared=*/false);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"), ImVec2(120, 0))) {
      pending_shared_confirmation_.reset();
      shared_object_count_ = 0;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void ObjectTileEditorPanel::RenderObjectPreview() {
  const auto* room = GetActiveRoom();
  if (room == nullptr) {
    gfx::Arena::Get().RetireBitmap(object_preview_bmp_);
    object_preview_bmp_ = gfx::Bitmap();
    return;
  }

  auto status = tile_editor_->RenderLayoutToBitmap(
      current_layout_, object_preview_bmp_, room->get_gfx_buffer().data(),
      current_palette_group_);
  if (status.ok()) {
    if (object_preview_bmp_.texture()) {
      object_preview_bmp_.UpdateTexture();
    } else {
      object_preview_bmp_.CreateTexture();
    }
    preview_dirty_ = false;
  } else {
    gfx::Arena::Get().RetireBitmap(object_preview_bmp_);
    object_preview_bmp_ = gfx::Bitmap();
  }
}

void ObjectTileEditorPanel::RenderTile8Atlas() {
  const auto* room = GetActiveRoom();
  if (room == nullptr) {
    gfx::Arena::Get().RetireBitmap(tile8_atlas_bmp_);
    tile8_atlas_bmp_ = gfx::Bitmap();
    return;
  }

  auto status = tile_editor_->BuildTile8Atlas(
      tile8_atlas_bmp_, room->get_gfx_buffer().data(), current_palette_group_,
      source_palette_,
      current_layout_.is_custom
          ? std::optional<int16_t>(current_layout_.object_id)
          : std::nullopt,
      source_attributes_, current_layout_.custom_subtype);
  if (status.ok()) {
    if (tile8_atlas_bmp_.texture()) {
      tile8_atlas_bmp_.UpdateTexture();
    } else {
      tile8_atlas_bmp_.CreateTexture();
    }
    atlas_dirty_ = false;
  } else {
    gfx::Arena::Get().RetireBitmap(tile8_atlas_bmp_);
    tile8_atlas_bmp_ = gfx::Bitmap();
  }
}

void ObjectTileEditorPanel::SyncSourceSelectionFromSelectedCell() {
  if (selected_cell_index_ < 0 ||
      selected_cell_index_ >= static_cast<int>(current_layout_.cells.size())) {
    SyncSourceAttributesFromSelectedCell();
    return;
  }

  const auto& cell = current_layout_.cells[selected_cell_index_];
  selected_source_tile_ = static_cast<int>(cell.tile_info.id_);

  const int cell_palette = static_cast<int>(cell.tile_info.palette_);
  if (source_palette_ != cell_palette) {
    source_palette_ = cell_palette;
    atlas_dirty_ = true;
  }
  SyncSourceAttributesFromSelectedCell();
}

void ObjectTileEditorPanel::SyncSourceAttributesFromSelectedCell() {
  uint16_t attributes = 0;
  if (current_layout_.is_custom && selected_cell_index_ >= 0 &&
      selected_cell_index_ < static_cast<int>(current_layout_.cells.size())) {
    attributes = gfx::TileInfoToWord(
                     current_layout_.cells[selected_cell_index_].tile_info) &
                 0xE000;
  }
  if (source_attributes_ != attributes) {
    source_attributes_ = attributes;
    atlas_dirty_ = true;
  }
}

void ObjectTileEditorPanel::DrawTileGrid() {
  if (preview_dirty_) {
    RenderObjectPreview();
  }

  ImGui::Text(tr("Object Tiles (%dx%d)"), current_layout_.bounds_width,
              current_layout_.bounds_height);

  if (current_layout_.is_custom) {
    // Custom patterns can span the full 64x64 buffer (2048px at this scale);
    // scroll them inside the fixed grid column so every cell stays reachable.
    constexpr float kMaxCustomGridHeight = 300.0f;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float grid_height =
        current_layout_.bounds_height * 8 * kTileGridScale;
    const float child_height =
        std::min(grid_height + style.WindowPadding.y * 2 + style.ScrollbarSize,
                 kMaxCustomGridHeight);
    if (ImGui::BeginChild("##CustomTileGridScroll", ImVec2(0, child_height),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      DrawTileGridCanvas();
    }
    ImGui::EndChild();
  } else {
    DrawTileGridCanvas();
  }

  // Show cell count
  int modified_count = 0;
  for (const auto& cell : current_layout_.cells) {
    if (cell.modified)
      ++modified_count;
  }
  ImGui::Text(tr("%zu tiles, %d modified"), current_layout_.cells.size(),
              modified_count);

  if (current_layout_.is_custom) {
    DrawCustomTileAdder();
  }
}

void ObjectTileEditorPanel::DrawTileGridCanvas() {
  constexpr float kScale = kTileGridScale;
  float grid_width = current_layout_.bounds_width * 8 * kScale;
  float grid_height = current_layout_.bounds_height * 8 * kScale;

  ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
  ImVec2 canvas_size(grid_width, grid_height);

  // Draw the preview bitmap as background
  if (object_preview_bmp_.is_active() && object_preview_bmp_.texture()) {
    ImGui::Image((ImTextureID)(intptr_t)object_preview_bmp_.texture(),
                 canvas_size);
  } else {
    ImGui::Dummy(canvas_size);
  }
  HandleTileGridSheetDrop();

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 grid_line_color = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.31f)));

  // Draw 8px grid overlay
  for (int gx = 0; gx <= current_layout_.bounds_width; ++gx) {
    float line_x = canvas_pos.x + gx * 8 * kScale;
    draw_list->AddLineV(line_x, canvas_pos.y, canvas_pos.y + grid_height,
                        grid_line_color);
  }
  for (int gy = 0; gy <= current_layout_.bounds_height; ++gy) {
    float line_y = canvas_pos.y + gy * 8 * kScale;
    draw_list->AddLineH(canvas_pos.x, canvas_pos.x + grid_width, line_y,
                        grid_line_color);
  }

  // Highlight selected cell
  if (selected_cell_index_ >= 0 &&
      selected_cell_index_ < static_cast<int>(current_layout_.cells.size())) {
    const auto& cell = current_layout_.cells[selected_cell_index_];
    ImVec2 cell_min(canvas_pos.x + cell.rel_x * 8 * kScale,
                    canvas_pos.y + cell.rel_y * 8 * kScale);
    ImVec2 cell_max(cell_min.x + 8 * kScale, cell_min.y + 8 * kScale);
    draw_list->AddRect(
        cell_min, cell_max,
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.selection_primary)),
        0.0f, 2.0f);
  }

  // Handle clicks on the grid
  if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
    ImVec2 mouse = ImGui::GetMousePos();
    int click_tile_x =
        static_cast<int>((mouse.x - canvas_pos.x) / (8 * kScale));
    int click_tile_y =
        static_cast<int>((mouse.y - canvas_pos.y) / (8 * kScale));

    // Find the cell at this position
    for (int idx = 0; idx < static_cast<int>(current_layout_.cells.size());
         ++idx) {
      if (current_layout_.cells[idx].rel_x == click_tile_x &&
          current_layout_.cells[idx].rel_y == click_tile_y) {
        selected_cell_index_ = idx;
        SyncSourceSelectionFromSelectedCell();
        break;
      }
    }
  }
}

void ObjectTileEditorPanel::DrawCustomTileAdder() {
  constexpr int kMaxCoordinate = kCustomObjectBufferTiles - 1;
  ImGui::TextUnformatted(tr("Destination (X/Y)"));
  ImGui::SetNextItemWidth(90);
  ImGui::SliderInt(tr("X##AddTileX"), &add_tile_x_, 0, kMaxCoordinate, "%d",
                   ImGuiSliderFlags_AlwaysClamp);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90);
  ImGui::SliderInt(tr("Y##AddTileY"), &add_tile_y_, 0, kMaxCoordinate, "%d",
                   ImGuiSliderFlags_AlwaysClamp);
  if (ImGui::Button(ICON_MD_ADD " Add Tile")) {
    const absl::Status status = AddCustomTileAt(add_tile_x_, add_tile_y_);
    if (!status.ok()) {
      SetActionStatus(ActionStatusTone::kError, std::string(status.message()));
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetItemTooltip(
        "%s", tr("Adds the selected source tile with its palette and "
                 "flip/priority attributes. An occupied position is "
                 "selected instead."));
  }
  if (ImGui::Button(ICON_MD_OPEN_WITH " Move Selected Tile")) {
    const absl::Status status =
        MoveSelectedCustomTileTo(add_tile_x_, add_tile_y_);
    if (!status.ok()) {
      SetActionStatus(ActionStatusTone::kError, std::string(status.message()));
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetItemTooltip(
        "%s", tr("Moves the selected tile to X/Y, keeping its tile, palette, "
                 "and flip/priority attributes. An occupied position is "
                 "refused; tiles are never swapped or overwritten."));
  }
  ImGui::TextDisabled(
      tr("Custom objects draw in a %dx%d tile buffer (X/Y 0-%d)."),
      kCustomObjectBufferTiles, kCustomObjectBufferTiles, kMaxCoordinate);
}

void ObjectTileEditorPanel::DrawSourceSheet() {
  if (atlas_dirty_) {
    RenderTile8Atlas();
  }

  ImGui::Text(tr("Source Tiles (Palette %d)"), source_palette_);

  // Palette selector
  ImGui::SameLine();
  ImGui::SetNextItemWidth(80);
  if (ImGui::SliderInt("##SrcPal", &source_palette_, 0, 7)) {
    atlas_dirty_ = true;
  }

  constexpr float kAtlasScale = 2.0f;
  float display_width = zelda3::ObjectTileEditor::kAtlasWidthPx * kAtlasScale;
  float display_height = zelda3::ObjectTileEditor::kAtlasHeightPx * kAtlasScale;

  ImVec2 atlas_pos = ImGui::GetCursorScreenPos();
  ImVec2 atlas_size(display_width, display_height);

  // Scrollable child for the atlas
  ImGui::BeginChild("##AtlasScroll", ImVec2(display_width + 16, 300),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);

  atlas_pos = ImGui::GetCursorScreenPos();

  if (tile8_atlas_bmp_.is_active() && tile8_atlas_bmp_.texture()) {
    ImGui::Image((ImTextureID)(intptr_t)tile8_atlas_bmp_.texture(), atlas_size);
  } else {
    ImGui::Dummy(atlas_size);
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 atlas_grid_color = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.24f)));

  // Draw 8px grid
  for (int gx = 0; gx <= zelda3::ObjectTileEditor::kAtlasTilesPerRow; ++gx) {
    float line_x = atlas_pos.x + gx * 8 * kAtlasScale;
    draw_list->AddLineV(line_x, atlas_pos.y, atlas_pos.y + display_height,
                        atlas_grid_color);
  }
  for (int gy = 0; gy <= zelda3::ObjectTileEditor::kAtlasTileRows; ++gy) {
    float line_y = atlas_pos.y + gy * 8 * kAtlasScale;
    draw_list->AddLineH(atlas_pos.x, atlas_pos.x + display_width, line_y,
                        atlas_grid_color);
  }

  // Highlight selected source tile
  if (selected_source_tile_ >= 0) {
    int src_col =
        selected_source_tile_ % zelda3::ObjectTileEditor::kAtlasTilesPerRow;
    int src_row =
        selected_source_tile_ / zelda3::ObjectTileEditor::kAtlasTilesPerRow;
    ImVec2 sel_min(atlas_pos.x + src_col * 8 * kAtlasScale,
                   atlas_pos.y + src_row * 8 * kAtlasScale);
    ImVec2 sel_max(sel_min.x + 8 * kAtlasScale, sel_min.y + 8 * kAtlasScale);
    draw_list->AddRect(sel_min, sel_max,
                       ImGui::GetColorU32(gui::ConvertColorToImVec4(
                           theme.selection_secondary)),
                       0.0f, 2.0f);
  }

  // Handle clicks on the atlas
  if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
    ImVec2 mouse = ImGui::GetMousePos();
    int click_col =
        static_cast<int>((mouse.x - atlas_pos.x) / (8 * kAtlasScale));
    int click_row =
        static_cast<int>((mouse.y - atlas_pos.y) / (8 * kAtlasScale));

    if (click_col >= 0 &&
        click_col < zelda3::ObjectTileEditor::kAtlasTilesPerRow &&
        click_row >= 0 &&
        click_row < zelda3::ObjectTileEditor::kAtlasTileRows) {
      int tile_id =
          click_row * zelda3::ObjectTileEditor::kAtlasTilesPerRow + click_col;
      selected_source_tile_ = tile_id;

      // If a cell is selected, replace its tile (disabled on read-only wall
      // profile overrides).
      if (!current_layout_.is_wall_profile_override &&
          selected_cell_index_ >= 0 &&
          selected_cell_index_ <
              static_cast<int>(current_layout_.cells.size())) {
        auto& cell = current_layout_.cells[selected_cell_index_];
        cell.tile_info.id_ = static_cast<uint16_t>(tile_id);
        cell.tile_info.palette_ = static_cast<uint8_t>(source_palette_);
        cell.modified = true;
        preview_dirty_ = true;
        ClearActionStatus();
      }
    }
  }

  ImGui::EndChild();

  if (selected_source_tile_ >= 0) {
    ImGui::Text(tr("Tile: 0x%03X"), selected_source_tile_);
  }
}

void ObjectTileEditorPanel::DrawTileProperties() {
  if (is_door_session_) {
    ImGui::TextDisabled(
        "Door tile words are read-only here; switch to Composite Pixel Paint "
        "above to edit the door's pixels.");
    return;
  }
  if (current_layout_.is_wall_profile_override) {
    ImGui::TextWrapped(
        "Tile words come from room wall profile #%u (read-only here). Edit "
        "Dungeons/Data/wall_profiles/ to change tile arrangement. Pixels and "
        "Plan Art still operate on these rendered tiles.",
        current_layout_.wall_profile_id);
    if (ImGui::SmallButton("Copy wall profile request")) {
      ImGui::SetClipboardText(BuildWallProfileRequestText().c_str());
    }
    return;
  }
  if (selected_cell_index_ < 0 ||
      selected_cell_index_ >= static_cast<int>(current_layout_.cells.size())) {
    ImGui::TextDisabled(tr("Select a tile cell to edit properties"));
    return;
  }

  auto& cell = current_layout_.cells[selected_cell_index_];
  ImGui::Text(tr("Cell (%d, %d)"), cell.rel_x, cell.rel_y);
  ImGui::SameLine();

  // Tile ID
  int tile_id = cell.tile_info.id_;
  ImGui::SetNextItemWidth(80);
  if (ImGui::InputInt(tr("ID"), &tile_id, 1, 16)) {
    cell.tile_info.id_ = static_cast<uint16_t>(tile_id & 0x3FF);
    cell.modified = true;
    preview_dirty_ = true;
    ClearActionStatus();
    SyncSourceSelectionFromSelectedCell();
  }
  ImGui::SameLine();

  // Palette
  int pal = cell.tile_info.palette_;
  ImGui::SetNextItemWidth(60);
  if (ImGui::SliderInt(tr("Pal"), &pal, 0, 7)) {
    cell.tile_info.palette_ = static_cast<uint8_t>(pal);
    cell.modified = true;
    preview_dirty_ = true;
    ClearActionStatus();
    SyncSourceSelectionFromSelectedCell();
  }
  ImGui::SameLine();

  // Flip flags
  if (ImGui::Checkbox(tr("H"), &cell.tile_info.horizontal_mirror_)) {
    cell.modified = true;
    preview_dirty_ = true;
    ClearActionStatus();
    SyncSourceAttributesFromSelectedCell();
  }
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("V"), &cell.tile_info.vertical_mirror_)) {
    cell.modified = true;
    preview_dirty_ = true;
    ClearActionStatus();
    SyncSourceAttributesFromSelectedCell();
  }
  ImGui::SameLine();
  if (ImGui::Checkbox(tr("Pri"), &cell.tile_info.over_)) {
    cell.modified = true;
    preview_dirty_ = true;
    ClearActionStatus();
    SyncSourceAttributesFromSelectedCell();
  }
}

absl::Status ObjectTileEditorPanel::WriteBackCurrentLayout() {
  if (current_layout_.is_custom) {
    project::YazeProject* project = ContentRegistry::Context::current_project();
    return tile_editor_->WriteBack(
        current_layout_,
        project != nullptr ? &project->custom_object_asset_sha256 : nullptr);
  }

  auto plan_or = tile_editor_->BuildStandardWritePlan(current_layout_);
  if (!plan_or.ok()) {
    return plan_or.status();
  }

  const auto& plan = *plan_or;
  if (!plan.writes_pattern_source() && standard_write_preflight_ &&
      !plan.write_ranges().empty()) {
    const absl::Status preflight =
        standard_write_preflight_(plan.write_ranges());
    if (!preflight.ok()) {
      return preflight;
    }
  }

  return tile_editor_->ApplyStandardWritePlan(plan);
}

void ObjectTileEditorPanel::ApplyChanges(bool confirm_shared) {
  if (current_layout_.is_wall_profile_override) {
    SetActionStatus(
        ActionStatusTone::kError,
        absl::StrFormat(ICON_MD_ERROR
                        " Wall profile #%u tile words are read-only here. "
                        "Edit Dungeons/Data/wall_profiles/ or use Pixels / "
                        "Plan Art.",
                        current_layout_.wall_profile_id));
    return;
  }
  // Resolve the complete source impact before every write, including
  // the second call after the user accepts the shared-data confirmation. A
  // malformed or unresolved object family must block the write rather than be
  // interpreted as an unshared source.
  const auto impact_snapshot_or = AnalyzeSourceImpactSnapshot();
  if (!impact_snapshot_or.ok()) {
    show_shared_confirm_ = false;
    shared_object_count_ = 0;
    pending_shared_confirmation_.reset();
    SetActionStatus(
        ActionStatusTone::kError,
        absl::StrFormat(ICON_MD_ERROR
                        " Apply blocked: source impact could not be resolved: "
                        "%s",
                        impact_snapshot_or.status().message()));
    return;
  }
  const SourceImpactSnapshot impact_snapshot = *impact_snapshot_or;
  const int shared_count = impact_snapshot.consumer_count;
  if (confirm_shared && shared_count > 1) {
    shared_object_count_ = shared_count;
    pending_shared_confirmation_ = impact_snapshot;
    show_shared_confirm_ = true;
    if (current_layout_.is_custom) {
      SetActionStatus(
          ActionStatusTone::kWarning,
          absl::StrFormat(
              ICON_MD_WARNING
              " Confirm shared asset publish: %d runtime slots use this "
              "file. This project-source edit is not covered by Ctrl+Z.",
              shared_count));
    } else {
      SetActionStatus(
          ActionStatusTone::kWarning,
          absl::StrFormat(ICON_MD_WARNING
                          " Confirm global apply: %d consumers use this tile "
                          "data. This edit is not covered by Ctrl+Z.",
                          shared_count));
    }
    return;
  }
  const bool missing_required_confirmation =
      shared_count > 1 && !pending_shared_confirmation_.has_value();
  const bool confirmed_impact_changed =
      pending_shared_confirmation_.has_value() &&
      *pending_shared_confirmation_ != impact_snapshot;
  if (!confirm_shared &&
      (missing_required_confirmation || confirmed_impact_changed)) {
    shared_object_count_ = shared_count;
    pending_shared_confirmation_ = impact_snapshot;
    show_shared_confirm_ = true;
    if (current_layout_.is_custom) {
      SetActionStatus(
          ActionStatusTone::kWarning,
          absl::StrFormat(
              ICON_MD_WARNING
              " Source impact changed; review and confirm the updated "
              "publish for %d runtime slots. This project-source edit is not "
              "covered by Ctrl+Z.",
              shared_count));
    } else {
      SetActionStatus(
          ActionStatusTone::kWarning,
          absl::StrFormat(
              ICON_MD_WARNING
              " Source impact changed; review and confirm the updated global "
              "apply for %d consumers. This edit is not covered by Ctrl+Z.",
              shared_count));
    }
    return;
  }

  show_shared_confirm_ = false;
  shared_object_count_ = 0;
  pending_shared_confirmation_.reset();

  auto status = WriteBackCurrentLayout();
  if (status.ok()) {
    if (current_layout_.pattern_source) {
      const auto refreshed =
          zelda3::CustomObjectManager::Get().GetTilePatterns();
      if (refreshed.ok() && *refreshed) {
        current_layout_.pattern_source = *refreshed;
      }
    }
    if (rooms_ != nullptr) {
      rooms_->ForEachMaterialized(
          [](int, zelda3::Room& room) { room.MarkObjectsDirty(); });
    }
    if (on_tiles_applied_) {
      on_tiles_applied_();
    }

    // Re-render the current room immediately. Other materialized rooms were
    // marked dirty above and refresh lazily when their canvases draw.
    if (HasRenderableRoomContext()) {
      auto& room = (*rooms_)[current_room_id_];
      room.MarkObjectsDirty();
      room.RenderRoomGraphics();
    }

    // Update both the cells and the authoritative source snapshot only after
    // the write succeeds. The next impact analysis reuses BuildStandardWritePlan
    // as its CAS gate, so leaving expected_words stale here would make every
    // later apply fail until the panel was reopened.
    for (auto& cell : current_layout_.cells) {
      if (cell.modified) {
        const uint16_t applied_word = gfx::TileInfoToWord(cell.tile_info);
        cell.original_word = applied_word;
        if (!current_layout_.is_custom &&
            current_layout_.source_provenance.has_value() &&
            cell.source_ref.has_value()) {
          const auto& source_ref = *cell.source_ref;
          auto& spans = current_layout_.source_provenance->spans;
          if (source_ref.span_index < spans.size() &&
              source_ref.word_index <
                  spans[source_ref.span_index].expected_words.size()) {
            spans[source_ref.span_index].expected_words[source_ref.word_index] =
                applied_word;
          }
        }
        cell.modified = false;
      }
    }
    if (current_layout_.is_custom) {
      SnapshotCustomBaseline();
    }

    RefreshRenderedViewsFromCurrentRoom();
    if (shared_count > 1) {
      if (current_layout_.is_custom) {
        SetActionStatus(
            ActionStatusTone::kSuccess,
            absl::StrFormat(
                ICON_MD_CHECK_CIRCLE
                " Published shared custom asset used by %d runtime slots.",
                shared_count));
      } else {
        SetActionStatus(
            ActionStatusTone::kSuccess,
            absl::StrFormat(
                ICON_MD_CHECK_CIRCLE
                " Applied changes to shared tile data used by %d consumers.",
                shared_count));
      }
    } else {
      ClearActionStatus();
    }
    return;
  }

  SetActionStatus(
      ActionStatusTone::kError,
      absl::StrFormat(ICON_MD_ERROR " Apply failed: %s", status.message()));
}

absl::StatusOr<zelda3::ObjectTileLayoutCopyResult>
ObjectTileEditorPanel::CopyLayoutFromObject(int16_t source_object_id) {
  if (!is_open_ || current_layout_.is_custom) {
    return absl::FailedPreconditionError(
        "Copy layout works on an open standard object");
  }
  if (current_layout_.is_wall_profile_override) {
    return absl::FailedPreconditionError(
        "Wall profile tile words are read-only here; copy the request to "
        "update Dungeons/Data/wall_profiles/");
  }
  if (source_object_id == current_object_id_) {
    return absl::InvalidArgumentError("Pick a different object to copy from");
  }
  if (!zelda3::ObjectTileEditor::HaveSameEditableShape(current_object_id_,
                                                       source_object_id)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Object 0x%03X is not the same shape as object 0x%03X",
                        source_object_id, current_object_id_));
  }
  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    return absl::FailedPreconditionError("No dungeon room is open");
  }
  auto source_or = tile_editor_->CaptureEditableObjectLayout(
      source_object_id, (*rooms_)[current_room_id_], current_palette_group_);
  if (!source_or.ok()) {
    return source_or.status();
  }
  auto result_or = current_layout_.CopyArrangementFrom(*source_or);
  if (result_or.ok() && result_or->changed > 0) {
    preview_dirty_ = true;
  }
  return result_or;
}

void ObjectTileEditorPanel::DrawCopyLayoutButton() {
  const auto candidates =
      zelda3::ObjectTileEditor::EditableObjectsWithSameShape(
          current_object_id_);
  {
    gui::DisabledScope disabled(candidates.empty());
    if (ImGui::Button(ICON_MD_CONTENT_COPY " Use layout")) {
      ImGui::OpenPopup("##CopyLayoutFrom");
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetItemTooltip(
        "%s", candidates.empty()
                  ? tr("No other object has this tile shape.")
                  : tr("Copy every tile from another object of the same "
                       "shape. Apply writes the copy. Revert discards it."));
  }
  if (!ImGui::BeginPopup("##CopyLayoutFrom")) {
    return;
  }
  ImGui::TextDisabled(tr("Same shape (%dx%d) as object 0x%03X"),
                      current_layout_.bounds_width,
                      current_layout_.bounds_height, current_object_id_);
  ImGui::Separator();
  for (const int16_t id : candidates) {
    const std::string label = absl::StrFormat("Object 0x%03X", id);
    if (!ImGui::Selectable(label.c_str())) {
      continue;
    }
    auto result_or = CopyLayoutFromObject(id);
    if (!result_or.ok()) {
      SetActionStatus(ActionStatusTone::kError,
                      std::string(result_or.status().message()));
    } else if (result_or->changed == 0) {
      SetActionStatus(ActionStatusTone::kWarning,
                      absl::StrFormat("Object 0x%03X already uses the same "
                                      "tiles; nothing changed.",
                                      id));
    } else {
      SetActionStatus(
          ActionStatusTone::kSuccess,
          absl::StrFormat("Copied %d tile(s) from object 0x%03X. Apply writes "
                          "them; Revert discards them.",
                          static_cast<int>(result_or->changed), id));
    }
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void ObjectTileEditorPanel::DrawActionBar(bool* p_open) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  int modified_count = 0;
  for (const auto& cell : current_layout_.cells) {
    if (cell.modified)
      ++modified_count;
  }

  const bool has_mods = modified_count > 0;
  // A pixel proposal cannot be applied with the ROM tile layout controls.
  // Keep those controls reachable when an earlier layout edit is pending.
  const bool show_layout_actions =
      edit_mode_ == EditMode::kTileComposition || has_mods;

  if (has_mods) {
    ImGui::Text(tr("%d tile(s) modified"), modified_count);
    ImGui::SameLine();
  }

  if (is_door_session_) {
    ImGui::TextDisabled(ICON_MD_INFO
                        " Door session: pixel strokes write directly to "
                        "loaded GFX sheets (Undo/Redo supported).");
  } else if (current_layout_.is_wall_profile_override) {
    ImGui::TextDisabled(ICON_MD_INFO
                        " Wall profile #%u (read-only tiles; Pixels/Plan Art "
                        "use rendered tiles).",
                        current_layout_.wall_profile_id);
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy wall profile request##ActionBar")) {
      ImGui::SetClipboardText(BuildWallProfileRequestText().c_str());
    }
    ImGui::SameLine();
  } else {
    // Shared tile data warning. Keep analysis errors visible here, but enforce
    // fail-closed behavior in ApplyChanges so the disabled-by-default standard
    // editor cannot silently turn an unknown impact into a write.
    const auto shared_count_or = GetDisplayedSharedTileDataUsageCount();
    if (!shared_count_or.ok()) {
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.error),
                         ICON_MD_ERROR " Source impact unavailable");
      if (ImGui::IsItemHovered()) {
        ImGui::SetItemTooltip("%s", shared_count_or.status().message().data());
      }
      ImGui::SameLine();
    } else if (*shared_count_or > 1) {
      const int shared_count = *shared_count_or;
      if (current_layout_.is_custom) {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                           ICON_MD_WARNING " Shared by %d runtime slots",
                           shared_count);
      } else {
        ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                           ICON_MD_WARNING " Shared by %d consumers",
                           shared_count);
      }
      if (ImGui::IsItemHovered()) {
        if (current_layout_.is_custom) {
          ImGui::SetItemTooltip(
              tr("%d fixed runtime slots resolve to this source file.\n"
                 "Publishing changes updates all of them.\nThis project "
                 "source-asset edit is not covered by Ctrl+Z."),
              shared_count);
        } else {
          std::string tip = absl::StrFormat(
              "This object reuses tile data with %d consumers.\nApplying "
              "changes will update every object or runtime consumer in that "
              "shared data group.\nThis shared tile edit is not covered by "
              "Ctrl+Z.",
              shared_count);
          if (!source_impact_display_cache_summary_.empty()) {
            tip += "\n";
            tip += source_impact_display_cache_summary_;
          }
          ImGui::SetItemTooltip("%s", tip.c_str());
        }
      }
      ImGui::SameLine();
    }

    if (show_layout_actions) {
      {
        gui::DisabledScope disabled(!has_mods);
        const char* primary_action_label =
            (current_layout_.is_custom || current_layout_.pattern_source)
                ? ICON_MD_SAVE " Publish Asset"
                : ICON_MD_SAVE " Apply";
        if (ImGui::Button(primary_action_label)) {
          ApplyChanges();
        }
      }

      ImGui::SameLine();

      // Revert button
      {
        gui::DisabledScope disabled(!has_mods);
        if (ImGui::Button(ICON_MD_UNDO " Revert")) {
          RevertCurrentLayout();
        }
      }

      ImGui::SameLine();

      if (edit_mode_ == EditMode::kTileComposition &&
          !current_layout_.is_custom) {
        DrawCopyLayoutButton();
        ImGui::SameLine();
      }
    }
  }

  const char* close_label = (has_mods || HasArtDraft())
                                ? ICON_MD_CLOSE " Discard & Close"
                                : ICON_MD_CLOSE " Close";
  if (ImGui::Button(close_label)) {
    if (p_open != nullptr) {
      *p_open = false;
    }
    Close();
    return;
  }
  if (has_mods && ImGui::IsItemHovered()) {
    ImGui::SetItemTooltip(
        "%s", tr("Close the panel and discard all unapplied tile changes."));
  }

  ImGui::Spacing();
  if (current_layout_.pattern_source) {
    const auto& path = current_layout_.pattern_source->source_path;
    ImGui::Text("Source: %s",
                std::filesystem::path(path).filename().string().c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", path.c_str());
  }
  if (show_layout_actions && !is_door_session_ &&
      !current_layout_.is_wall_profile_override) {
    ImGui::TextDisabled(
        "%s", (current_layout_.is_custom || current_layout_.pattern_source)
                  ? ICON_MD_INFO " Project source edit. Ctrl+Z cannot undo it."
                  : ICON_MD_INFO
                  " Global ROM tile edit. Ctrl+Z cannot undo it.");
  }

  if (action_status_tone_ != ActionStatusTone::kNone &&
      !action_status_message_.empty()) {
    ImVec4 status_color = gui::ConvertColorToImVec4(theme.text_secondary);
    switch (action_status_tone_) {
      case ActionStatusTone::kWarning:
        status_color = gui::ConvertColorToImVec4(theme.warning);
        break;
      case ActionStatusTone::kSuccess:
        status_color = gui::ConvertColorToImVec4(theme.success);
        break;
      case ActionStatusTone::kError:
        status_color = gui::ConvertColorToImVec4(theme.error);
        break;
      case ActionStatusTone::kNone:
        break;
    }

    ImGui::Spacing();
    gui::StyleColorGuard status_text(ImGuiCol_Text, status_color);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextUnformatted(action_status_message_.c_str());
  }
}

void ObjectTileEditorPanel::RequestSafeWindowClose(bool* p_open) {
  if (HasUnappliedChanges()) {
    if (p_open != nullptr) {
      *p_open = false;
    }
    if (HasArtDraft()) {
      SetActionStatus(ActionStatusTone::kWarning,
                      "Your draft was kept. Reopen Edit Object to continue.");
      return;
    }
    SetActionStatus(
        ActionStatusTone::kWarning, ICON_MD_WARNING
        " Unapplied tile changes were kept. Reopen the panel to continue, or "
        "use Discard & Close to throw them away.");
    return;
  }

  if (p_open != nullptr) {
    *p_open = false;
  }
  Close();
}

void ObjectTileEditorPanel::HandleKeyboardShortcuts(bool* p_open) {
  if (ImGui::GetIO().WantTextInput)
    return;
  // Only handle shortcuts when this window is focused
  if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    return;
  if (current_layout_.cells.empty())
    return;

  int cell_count = static_cast<int>(current_layout_.cells.size());

  // Arrow keys: navigate selected cell by spatial position
  auto find_neighbor = [&](int dx, int dy) -> int {
    if (selected_cell_index_ < 0)
      return 0;
    const auto& cur = current_layout_.cells[selected_cell_index_];
    int target_x = cur.rel_x + dx;
    int target_y = cur.rel_y + dy;
    for (int i = 0; i < cell_count; ++i) {
      if (current_layout_.cells[i].rel_x == target_x &&
          current_layout_.cells[i].rel_y == target_y) {
        return i;
      }
    }
    return selected_cell_index_;
  };

  if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) {
    selected_cell_index_ = find_neighbor(-1, 0);
    SyncSourceSelectionFromSelectedCell();
  }
  if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) {
    selected_cell_index_ = find_neighbor(1, 0);
    SyncSourceSelectionFromSelectedCell();
  }
  if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) {
    selected_cell_index_ = find_neighbor(0, -1);
    SyncSourceSelectionFromSelectedCell();
  }
  if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)) {
    selected_cell_index_ = find_neighbor(0, 1);
    SyncSourceSelectionFromSelectedCell();
  }

  // Number keys 0-7: set palette on selected cell
  if (edit_mode_ == EditMode::kTileComposition &&
      !current_layout_.is_wall_profile_override && !ImGui::GetIO().KeyCtrl &&
      !ImGui::GetIO().KeySuper && selected_cell_index_ >= 0 &&
      selected_cell_index_ < cell_count) {
    auto& cell = current_layout_.cells[selected_cell_index_];
    for (int key = 0; key <= 7; ++key) {
      if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + key), false)) {
        cell.tile_info.palette_ = static_cast<uint8_t>(key);
        cell.modified = true;
        preview_dirty_ = true;
        ClearActionStatus();
        SyncSourceSelectionFromSelectedCell();
      }
    }

    // H: toggle horizontal flip
    if (ImGui::IsKeyPressed(ImGuiKey_H, false)) {
      cell.tile_info.horizontal_mirror_ = !cell.tile_info.horizontal_mirror_;
      cell.modified = true;
      preview_dirty_ = true;
      ClearActionStatus();
      SyncSourceAttributesFromSelectedCell();
    }

    // V: toggle vertical flip
    if (ImGui::IsKeyPressed(ImGuiKey_V, false)) {
      cell.tile_info.vertical_mirror_ = !cell.tile_info.vertical_mirror_;
      cell.modified = true;
      preview_dirty_ = true;
      ClearActionStatus();
      SyncSourceAttributesFromSelectedCell();
    }

    // P: toggle priority
    if (ImGui::IsKeyPressed(ImGuiKey_P, false)) {
      cell.tile_info.over_ = !cell.tile_info.over_;
      cell.modified = true;
      preview_dirty_ = true;
      ClearActionStatus();
      SyncSourceAttributesFromSelectedCell();
    }
  }

  // Escape: deselect or close
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    if (selected_cell_index_ >= 0) {
      selected_cell_index_ = -1;
      SyncSourceAttributesFromSelectedCell();
    } else {
      RequestSafeWindowClose(p_open);
    }
    return;
  }

  // Tab: cycle to next cell
  if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
    if (cell_count > 0) {
      selected_cell_index_ = (selected_cell_index_ + 1) % cell_count;
      SyncSourceSelectionFromSelectedCell();
    }
  }

  if (edit_mode_ == EditMode::kCompositePixelPaint && !stroke_active_) {
    const auto& io = ImGui::GetIO();
    const bool accel = io.KeyCtrl || io.KeySuper;
    if (accel && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
      if (io.KeyShift && paint_undo_manager_.CanRedo()) {
        const auto st = paint_undo_manager_.Redo();
        if (st.ok()) {
          RefreshLoadedRoomsAfterSheetMutation();
        } else {
          SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
        }
      } else if (!io.KeyShift && paint_undo_manager_.CanUndo()) {
        const auto st = paint_undo_manager_.Undo();
        if (st.ok()) {
          RefreshLoadedRoomsAfterSheetMutation();
        } else {
          SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
        }
      }
    } else if (accel && ImGui::IsKeyPressed(ImGuiKey_Y, false) &&
               paint_undo_manager_.CanRedo()) {
      const auto st = paint_undo_manager_.Redo();
      if (st.ok()) {
        RefreshLoadedRoomsAfterSheetMutation();
      } else {
        SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
      }
    }
  }
}

std::optional<ObjectTileEditorPanel::CompositePixelMapping>
ObjectTileEditorPanel::ResolveCompositePixel(const GraphicsEditContext& context,
                                             int px, int py) {
  if (px < 0 || py < 0 || px >= context.pattern_width ||
      py >= context.pattern_height) {
    return std::nullopt;
  }
  const int tx = px / 8;
  const int ty = py / 8;
  const int lx = px % 8;
  const int ly = py % 8;

  for (size_t idx = context.pattern_cells.size(); idx-- > 0;) {
    const auto& cell = context.pattern_cells[idx];
    if (cell.x != tx || cell.y != ty || cell.target >= context.targets.size()) {
      continue;
    }
    const auto& target = context.targets[cell.target];
    if (target.tile_index >= 64) {
      continue;
    }
    const int src_x = cell.hflip ? (7 - lx) : lx;
    const int src_y = cell.vflip ? (7 - ly) : ly;
    const int sheet_x = static_cast<int>(target.tile_index % 16) * 8 + src_x;
    const int sheet_y = static_cast<int>(target.tile_index / 16) * 8 + src_y;
    CompositePixelMapping mapping;
    mapping.cell_index = idx;
    mapping.target_index = cell.target;
    mapping.sheet_id = target.sheet_id;
    mapping.tile_index = target.tile_index;
    mapping.cell_x = cell.x;
    mapping.cell_y = cell.y;
    mapping.src_x = src_x;
    mapping.src_y = src_y;
    mapping.sheet_offset = static_cast<uint16_t>(sheet_y * 128 + sheet_x);
    mapping.hflip = cell.hflip;
    mapping.vflip = cell.vflip;
    return mapping;
  }
  return std::nullopt;
}

void ObjectTileEditorPanel::SyncPaintStateWithRoom(const zelda3::Room& room) {
  auto* gd = const_cast<zelda3::GameData*>(room.game_data());
  if (gd == nullptr) {
    gd = ContentRegistry::Context::game_data();
  }
  if (paint_gfx_state_.game_data != gd) {
    AttachSheetStore(paint_gfx_state_, gd);
  }
  paint_gfx_state_.source_context.reset();
  paint_gfx_state_.selection = {};
}

bool ObjectTileEditorPanel::EnsureCompositeContext() {
  if (is_door_session_) {
    return composite_context_.has_value() &&
           !composite_context_->targets.empty() &&
           !composite_context_->pattern_cells.empty();
  }
  const auto* room = GetActiveRoom();
  if (room == nullptr || current_layout_.cells.empty()) {
    return false;
  }

  SyncPaintStateWithRoom(*room);
  const auto& colors = room->rendered_palette();
  const auto blocks = room->blocks();

  GraphicsEditContext ctx;
  ctx.owner = paint_gfx_state_.game_data;
  ctx.label = BuildWindowTitle();
  ctx.resolved = zelda3::DescribeDungeonGraphicsContext(*room);
  ctx.pattern_width = std::max(1, current_layout_.bounds_width) * 8;
  ctx.pattern_height = std::max(1, current_layout_.bounds_height) * 8;

  std::map<std::pair<uint16_t, uint8_t>, size_t> target_indices;
  for (const auto& cell : current_layout_.cells) {
    const uint16_t tid = cell.tile_info.id_;
    const uint8_t pal_row = cell.tile_info.palette_;
    if (tid >= 512 || pal_row >= 8 || (tid >= 0x1B0 && tid < 0x1D0)) {
      continue;
    }
    const uint8_t orient = (cell.tile_info.horizontal_mirror_ ? 1 : 0) |
                           (cell.tile_info.vertical_mirror_ ? 2 : 0);
    const uint8_t orient_bit = static_cast<uint8_t>(1 << orient);
    const auto [it, inserted] = target_indices.emplace(
        std::make_pair(tid, pal_row), ctx.targets.size());
    size_t target_idx = it->second;
    if (!inserted) {
      ctx.targets[target_idx].source_orientation_mask |= orient_bit;
    } else {
      const int slot = tid / 64;
      const int half = room->BackgroundPaletteOffset(slot);
      std::vector<gfx::SnesColor> palette_colors;
      const size_t offset = static_cast<size_t>(pal_row) * 16;
      if (colors.size() >= offset + 16) {
        for (int index = 0; index < 8; ++index) {
          const auto& c = colors[offset + (index == 0 ? 0 : half + index)];
          palette_colors.emplace_back(c.r, c.g, c.b);
        }
      } else {
        for (int index = 0; index < 8; ++index) {
          const uint8_t g = static_cast<uint8_t>((index * 255) / 7);
          palette_colors.emplace_back(g, g, g);
        }
      }
      ctx.targets.push_back({
          .sheet_id = blocks[static_cast<size_t>(slot)],
          .tile_index = static_cast<uint16_t>(tid % 64),
          .label =
              absl::StrFormat("Tile %03X / slot %d / sheet %02X / row %d %s",
                              tid, slot, blocks[static_cast<size_t>(slot)],
                              pal_row, half == 8 ? "right" : "left"),
          .palette = gfx::SnesPalette(palette_colors),
          .source_orientation_mask = orient_bit,
      });
    }
    ctx.pattern_cells.push_back({cell.rel_x, cell.rel_y, target_idx,
                                 cell.tile_info.horizontal_mirror_,
                                 cell.tile_info.vertical_mirror_});
  }

  if (ctx.targets.empty() || ctx.pattern_cells.empty()) {
    return false;
  }
  composite_context_ = std::move(ctx);
  if (active_paint_target_ >= composite_context_->targets.size()) {
    active_paint_target_ = 0;
  }
  return true;
}

bool ObjectTileEditorPanel::CanSavePaint(const GraphicsEditContext& ctx) {
  if (!graphics_save_owner_)
    return true;
  auto* owner = graphics_save_owner_();
  if (!owner || !ctx.owner || owner->game_data != ctx.owner ||
      !ActiveSheetStore(*owner))
    return false;
  const auto* room = GetActiveRoom();
  if (!room || room->game_data() != owner->game_data)
    return false;
  const auto world = owner->game_data->RoomWindowWorld(room->id());
  for (const auto& target : ctx.targets) {
    if (!room->UsesDirectGraphicsSheet(target.sheet_id))
      return false;
    if (CanEditOosgWorldSheet(*owner, target.sheet_id) &&
        !CheckGraphicsPlane(*owner, target.sheet_id, world, true).ok())
      return false;
  }
  paint_gfx_state_.oosg_edit_world = world;
  return true;
}

void ObjectTileEditorPanel::RefreshLoadedRoomsAfterSheetMutation() {
  // Pixel history is local to this panel. Project Save reads the session's
  // Graphics editor, including after a save followed by Undo or Redo.
  if (graphics_save_owner_) {
    auto* owner = graphics_save_owner_();
    if (owner && owner->game_data == paint_gfx_state_.game_data) {
      for (auto sheet : paint_gfx_state_.modified_sheets) {
        if (const auto it = paint_gfx_state_.oosg_modified_worlds.find(sheet);
            it != paint_gfx_state_.oosg_modified_worlds.end()) {
          owner->oosg_modified_worlds[sheet].insert(it->second.begin(),
                                                    it->second.end());
        }
        owner->MarkSheetModified(sheet);
      }
      paint_gfx_state_.ClearModifiedSheets();
    }
  }
  composite_dirty_ = true;
  preview_dirty_ = true;
  atlas_dirty_ = true;
  if (rooms_ != nullptr) {
    for (int i = 0; i < static_cast<int>(rooms_->size()); ++i) {
      if (auto* loaded = rooms_->GetIfLoaded(i)) {
        if (i == current_room_id_ || loaded->SourceSheetsChanged()) {
          loaded->MarkGraphicsDirty();
          loaded->LoadRoomGraphics();
          loaded->RenderRoomGraphics();
        }
      }
    }
  }
  if (on_tiles_applied_) {
    on_tiles_applied_();
  }
}

void ObjectTileEditorPanel::HandleCompositeDragDrops(
    const GraphicsEditContext& ctx) {
  if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  auto* store = ActiveSheetStore(paint_gfx_state_);
  if (const ImGuiPayload* art_payload =
          ImGui::AcceptDragDropPayload(gui::kDragPayloadCatalogArt);
      art_payload &&
      art_payload->DataSize == sizeof(gui::CatalogArtDragPayload)) {
    const auto drop =
        *static_cast<const gui::CatalogArtDragPayload*>(art_payload->Data);
    if (!is_door_session_) {
      if (!art_)
        art_ = std::make_unique<ObjectArt>();
      art_->Pick(drop);
      edit_mode_ = EditMode::kPlanArt;
      ImGui::EndDragDropTarget();
      return;
    }
    auto asset_or = ResolveCatalogArtPayload(drop);
    if (!asset_or.ok()) {
      SetActionStatus(ActionStatusTone::kError,
                      std::string(asset_or.status().message()));
    } else if (store == nullptr) {
      SetActionStatus(ActionStatusTone::kError,
                      "Graphics sheet store unavailable for catalog drop");
    } else {
      GraphicsEditContext drop_ctx = ctx;
      drop_ctx.owner = paint_gfx_state_.game_data;
      drop_ctx.resolve_live_source =
          [rooms = rooms_, room_id = current_room_id_,
           is_door = is_door_session_, door_idx = current_door_index_,
           snapshot = ctx](GraphicsEditContext& out) -> absl::Status {
        if (is_door && rooms != nullptr) {
          const auto* r = rooms->GetIfLoaded(room_id);
          if (r == nullptr || door_idx >= r->GetDoors().size()) {
            return absl::FailedPreconditionError(
                "Room or door is no longer loaded");
          }
          auto fresh = MakeDungeonDoorGraphicsEditContext(
              *r, r->GetDoors()[door_idx], snapshot.owner);
          if (!fresh.ok()) {
            return fresh.status();
          }
          out = std::move(*fresh);
          return absl::OkStatus();
        }
        out = snapshot;
        out.resolve_live_source = snapshot.resolve_live_source;
        return absl::OkStatus();
      };
      paint_gfx_state_.source_context = drop_ctx;
      ++paint_gfx_state_.source_context_revision;

      const CatalogArtRect crop{drop.x, drop.y, drop.width, drop.height};
      auto plan_or =
          PlanCatalogObjectTransfer(paint_gfx_state_, *asset_or, crop);
      absl::Status apply_status = plan_or.status();
      if (plan_or.ok()) {
        apply_status = ApplyPixelIndexPlan(paint_gfx_state_,
                                           paint_undo_manager_, *plan_or);
      }
      paint_gfx_state_.source_context.reset();
      if (apply_status.ok()) {
        RefreshLoadedRoomsAfterSheetMutation();
        SetActionStatus(
            ActionStatusTone::kSuccess,
            absl::StrFormat("Applied %dx%d catalog art (%d sheets "
                            "updated; Undo restores)",
                            crop.width, crop.height,
                            static_cast<int>(plan_or->sheets.size())));
      } else {
        SetActionStatus(ActionStatusTone::kError,
                        std::string(apply_status.message()));
      }
    }
  } else if (const ImGuiPayload* sheet_payload =
                 ImGui::AcceptDragDropPayload(gui::kDragPayloadGfxSheet);
             sheet_payload &&
             sheet_payload->DataSize == sizeof(gui::GfxSheetDragPayload)) {
    const auto drop =
        *static_cast<const gui::GfxSheetDragPayload*>(sheet_payload->Data);
    if (store == nullptr || !store->HasSheet(drop.sheet_id) ||
        zelda3::GetGfxSheetStorageKind(drop.sheet_id) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      SetActionStatus(ActionStatusTone::kError,
                      "Dropped sheet is unavailable or compressed 2bpp");
    } else if (!ctx.targets.empty()) {
      const ImVec2 mouse = ImGui::GetMousePos();
      const ImVec2 rmin = ImGui::GetItemRectMin();
      const int hover_px =
          std::clamp(static_cast<int>((mouse.x - rmin.x) / composite_zoom_), 0,
                     std::max(0, ctx.pattern_width - 1));
      const int hover_py =
          std::clamp(static_cast<int>((mouse.y - rmin.y) / composite_zoom_), 0,
                     std::max(0, ctx.pattern_height - 1));
      size_t target_idx =
          std::min(active_paint_target_, ctx.targets.size() - 1);
      if (const auto mapped = ResolveCompositePixel(ctx, hover_px, hover_py)) {
        target_idx = mapped->target_index;
      }
      const auto& dst = ctx.targets[target_idx];
      if (!store->HasSheet(dst.sheet_id) || dst.sheet_id == drop.sheet_id) {
        SetActionStatus(ActionStatusTone::kError,
                        dst.sheet_id == drop.sheet_id
                            ? "Source and target sheet are identical"
                            : "Target sheet unavailable");
      } else {
        const auto src_span = store->Sheet(drop.sheet_id);
        const auto dst_span = store->Sheet(dst.sheet_id);
        std::vector<uint8_t> after_pixels(dst_span.begin(), dst_span.end());
        const int tx = dst.tile_index % 16;
        const int ty = dst.tile_index / 16;
        const uint8_t max_color = (paint_bpp_ == 4) ? 15 : 7;
        for (int ly = 0; ly < 8; ++ly) {
          for (int lx = 0; lx < 8; ++lx) {
            const size_t off = static_cast<size_t>(ty * 8 + ly) * 128 +
                               static_cast<size_t>(tx * 8 + lx);
            after_pixels[off] =
                std::min<uint8_t>(src_span[off] & 0x0F, max_color);
          }
        }
        std::vector<PixelIndexTarget> targets{PixelIndexTarget{
            .sheet_id = dst.sheet_id,
            .tile_index = dst.tile_index,
            .pixel_mask = ~uint64_t{0},
            .hflip = false,
            .vflip = false,
        }};
        std::map<uint16_t, std::vector<uint8_t>> after_sheets;
        after_sheets.emplace(dst.sheet_id, std::move(after_pixels));
        const absl::Status st = CommitCompositePixelEdit(
            targets, after_sheets,
            absl::StrFormat("Copy tile $%02X from Sheet $%02X", dst.tile_index,
                            drop.sheet_id));
        if (st.ok()) {
          SetActionStatus(
              ActionStatusTone::kSuccess,
              absl::StrFormat("Copied Tile $%02X from Sheet $%02X into $%02X",
                              dst.tile_index, drop.sheet_id, dst.sheet_id));
        } else {
          SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
        }
      }
    }
  }
  ImGui::EndDragDropTarget();
}

void ObjectTileEditorPanel::HandleTileGridSheetDrop() {
  gui::GfxSheetDragPayload drop{};
  if (!gui::AcceptGfxSheetDrop(&drop)) {
    return;
  }
  const auto* room = GetActiveRoom();
  if (room == nullptr) {
    return;
  }
  SyncPaintStateWithRoom(*room);
  const auto* store = ActiveSheetStore(paint_gfx_state_);
  if (store == nullptr || !store->HasSheet(drop.sheet_id) ||
      zelda3::GetGfxSheetStorageKind(drop.sheet_id) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp) {
    SetActionStatus(ActionStatusTone::kError,
                    "Dropped sheet is unavailable or compressed 2bpp");
    return;
  }
  int target_cell_idx = selected_cell_index_;
  const ImVec2 rmin = ImGui::GetItemRectMin();
  const ImVec2 mouse = ImGui::GetMousePos();
  const int click_tx =
      static_cast<int>((mouse.x - rmin.x) / (8.0f * kTileGridScale));
  const int click_ty =
      static_cast<int>((mouse.y - rmin.y) / (8.0f * kTileGridScale));
  for (int i = 0; i < static_cast<int>(current_layout_.cells.size()); ++i) {
    if (current_layout_.cells[i].rel_x == click_tx &&
        current_layout_.cells[i].rel_y == click_ty) {
      target_cell_idx = i;
      break;
    }
  }
  if (target_cell_idx < 0 ||
      target_cell_idx >= static_cast<int>(current_layout_.cells.size())) {
    SetActionStatus(ActionStatusTone::kError,
                    "Drop onto an occupied tile cell to copy from sheet");
    return;
  }
  const uint16_t tid = current_layout_.cells[target_cell_idx].tile_info.id_;
  if (tid >= 512) {
    return;
  }
  const int slot = tid / 64;
  const uint16_t dst_sheet = room->blocks()[static_cast<size_t>(slot)];
  if (!EnsureCompositeContext() || !CanSavePaint(*composite_context_) ||
      !PaintRestriction(*composite_context_).empty()) {
    SetActionStatus(ActionStatusTone::kWarning,
                    "Sheet copy unavailable. Use Pixels for a proposal.");
    return;
  }
  const uint16_t tile_idx = static_cast<uint16_t>(tid % 64);
  if (!store->HasSheet(dst_sheet) || dst_sheet == drop.sheet_id) {
    SetActionStatus(ActionStatusTone::kError,
                    dst_sheet == drop.sheet_id
                        ? "Source and target sheet are identical"
                        : "Target sheet unavailable");
    return;
  }
  const auto src_span = store->Sheet(drop.sheet_id);
  const auto dst_span = store->Sheet(dst_sheet);
  std::vector<uint8_t> after_pixels(dst_span.begin(), dst_span.end());
  const int tx = tile_idx % 16;
  const int ty = tile_idx / 16;
  const uint8_t max_color = (paint_bpp_ == 4) ? 15 : 7;
  for (int ly = 0; ly < 8; ++ly) {
    for (int lx = 0; lx < 8; ++lx) {
      const size_t off = static_cast<size_t>(ty * 8 + ly) * 128 +
                         static_cast<size_t>(tx * 8 + lx);
      after_pixels[off] = std::min<uint8_t>(src_span[off] & 0x0F, max_color);
    }
  }
  std::vector<PixelIndexTarget> targets{PixelIndexTarget{
      .sheet_id = dst_sheet,
      .tile_index = tile_idx,
      .pixel_mask = ~uint64_t{0},
      .hflip = false,
      .vflip = false,
  }};
  std::map<uint16_t, std::vector<uint8_t>> after_sheets;
  after_sheets.emplace(dst_sheet, std::move(after_pixels));
  const absl::Status st = CommitCompositePixelEdit(
      targets, after_sheets,
      absl::StrFormat("Copy tile $%02X from Sheet $%02X", tile_idx,
                      drop.sheet_id));
  if (st.ok()) {
    SetActionStatus(
        ActionStatusTone::kSuccess,
        absl::StrFormat("Copied Tile $%02X from Sheet $%02X into $%02X",
                        tile_idx, drop.sheet_id, dst_sheet));
  } else {
    SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
  }
}

void ObjectTileEditorPanel::RenderCompositePaintBitmap(
    const GraphicsEditContext& ctx) {
  const int w = std::max(8, ctx.pattern_width);
  const int h = std::max(8, ctx.pattern_height);
  const auto* store = ActiveSheetStore(paint_gfx_state_);
  const auto* room = GetActiveRoom();

  std::vector<SDL_Color> pal(256, SDL_Color{0, 0, 0, 0});
  for (size_t ti = 0; ti < ctx.targets.size() && ti < 15; ++ti) {
    const auto& target = ctx.targets[ti];
    for (int c = 1; c < 16; ++c) {
      SDL_Color col{200, 200, 200, 255};
      if (static_cast<size_t>(c) < target.palette.size()) {
        const auto rgb = target.palette[static_cast<size_t>(c)].rgb();
        col = {static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
               static_cast<Uint8>(rgb.z), 255};
      } else if (c >= 8 && static_cast<size_t>(c - 8) < target.palette.size()) {
        const auto rgb = target.palette[static_cast<size_t>(c - 8)].rgb();
        col = {static_cast<Uint8>(rgb.x), static_cast<Uint8>(rgb.y),
               static_cast<Uint8>(rgb.z), 255};
      }
      pal[(ti + 1) * 16 + static_cast<size_t>(c)] = col;
    }
  }

  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h, 0);
  const std::array<uint8_t, 0x10000>* fallback_gfx =
      room != nullptr ? &room->get_gfx_buffer() : nullptr;

  auto sample_sheet_pixel = [&](uint16_t sheet_id,
                                uint16_t sheet_offset) -> uint8_t {
    if (stroke_active_) {
      if (auto it = stroke_working_sheets_.find(sheet_id);
          it != stroke_working_sheets_.end() &&
          sheet_offset < it->second.size()) {
        return it->second[sheet_offset] & 0x0F;
      }
    }
    if (store != nullptr && store->HasSheet(sheet_id)) {
      const auto span = store->Sheet(sheet_id);
      if (sheet_offset < span.size()) {
        return span[sheet_offset] & 0x0F;
      }
    }
    if (room != nullptr && fallback_gfx != nullptr) {
      const auto blocks = room->blocks();
      for (int s = 0; s < 8; ++s) {
        if (blocks[static_cast<size_t>(s)] == sheet_id) {
          const size_t idx = static_cast<size_t>(s) * 4096 + sheet_offset;
          if (idx < fallback_gfx->size()) {
            return (*fallback_gfx)[idx] & 0x0F;
          }
        }
      }
    }
    return 0;
  };

  for (int py = 0; py < h; ++py) {
    for (int px = 0; px < w; ++px) {
      const auto m = ResolveCompositePixel(ctx, px, py);
      if (!m.has_value()) {
        continue;
      }
      const uint8_t color_idx =
          sample_sheet_pixel(m->sheet_id, m->sheet_offset);
      if (color_idx == 0) {
        continue;
      }
      const size_t band = (m->target_index % 15) + 1;
      pixels[static_cast<size_t>(py) * w + px] =
          static_cast<uint8_t>(band * 16 + (color_idx & 0x0F));
    }
  }

  gfx::Arena::Get().RetireBitmap(composite_paint_bmp_);
  composite_paint_bmp_.Create(w, h, 8, pixels);
  composite_paint_bmp_.metadata().purpose =
      gfx::Bitmap::BitmapPurpose::kPreview;
  composite_paint_bmp_.SetPalette(pal);
  if (composite_paint_bmp_.is_active() &&
      composite_paint_bmp_.surface() != nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &composite_paint_bmp_);
  }
  composite_dirty_ = false;
}

void ObjectTileEditorPanel::DrawCompositePaletteStrip(
    const GraphicsEditContext& ctx) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const size_t target_idx =
      std::min(active_paint_target_, ctx.targets.size() - 1);
  const auto& active_target = ctx.targets[target_idx];
  const auto* room = GetActiveRoom();

  int slot = -1;
  int pal_row = 2;
  int half_offset = 0;
  if (room != nullptr) {
    const auto blocks = room->blocks();
    for (int s = 0; s < 8; ++s) {
      if (blocks[static_cast<size_t>(s)] == active_target.sheet_id) {
        slot = s;
        break;
      }
    }
    if (slot >= 0) {
      half_offset = room->BackgroundPaletteOffset(slot);
    }
  }
  if (active_target.writable_palette.has_value()) {
    pal_row = active_target.writable_palette->row;
    half_offset = active_target.writable_palette->half_offset;
  } else if (!is_door_session_ && room) {
    for (const auto& cell : ctx.pattern_cells) {
      if (cell.target != target_idx)
        continue;
      if (auto* original = current_layout_.FindCell(cell.x, cell.y)) {
        pal_row = original->tile_info.palette_;
        half_offset =
            room->BackgroundPaletteOffset(original->tile_info.id_ / 64);
      }
      break;
    }
  }

  std::array<ImVec4, 16> row_colors{};
  if (room != nullptr && room->rendered_palette().size() >=
                             static_cast<size_t>(pal_row * 16 + 16)) {
    const auto& rpal = room->rendered_palette();
    for (int c = 0; c < 16; ++c) {
      const auto& sc = rpal[static_cast<size_t>(pal_row * 16 + c)];
      row_colors[static_cast<size_t>(c)] = ImVec4(
          sc.r / 255.0f, sc.g / 255.0f, sc.b / 255.0f, c == 0 ? 0.0f : 1.0f);
    }
  } else {
    for (int c = 0; c < 16; ++c) {
      if (static_cast<size_t>(c) < active_target.palette.size()) {
        row_colors[static_cast<size_t>(c)] =
            gui::ConvertSnesColorToImVec4(active_target.palette[c]);
      } else {
        row_colors[static_cast<size_t>(c)] = gui::ConvertSnesColorToImVec4(
            active_target.palette[c % std::max<size_t>(
                                          1, active_target.palette.size())]);
      }
      row_colors[static_cast<size_t>(c)].w = c == 0 ? 0.0f : 1.0f;
    }
  }

  // Unmistakable 3BPP vs 4BPP banner right beside the palette strip.
  const bool is_4bpp = (paint_bpp_ == 4);
  const std::string format_badge =
      is_4bpp ? "[4BPP · 0–15 · Full 16-Color]"
              : absl::StrFormat("[3BPP · 0–7 · %s]", half_offset >= 8
                                                         ? "High Half (8–15)"
                                                         : "Low Half (0–7)");
  ImGui::TextColored(
      gui::ConvertColorToImVec4(is_4bpp ? theme.accent : theme.info), "%s",
      format_badge.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(is_4bpp ? "Use 3BPP##BppMode" : "Use 4BPP##BppMode")) {
    SetPaintBpp(is_4bpp ? 3 : 4);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", is_4bpp
                  ? "Switch back to 3BPP (indices 0–7, locking 8–15)."
                  : "Enable 4BPP (indices 0–15) for 16-color custom sheets.");
  }

  const float swatch_sz = ImGui::GetFrameHeight();
  const float spacing = 3.0f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImU32 sel_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.accent));
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;

  for (int i = 0; i < 16; ++i) {
    if (i > 0) {
      if (i == 8 && ImGui::GetCursorScreenPos().x + (swatch_sz + spacing) * 8 >
                        row_right) {
        // Wrap cleanly into two rows of 8 in narrow sidebars.
      } else if (ImGui::GetItemRectMax().x + spacing + swatch_sz <= row_right) {
        ImGui::SameLine(0.0f, spacing);
      }
    }
    const bool locked = (!is_4bpp && i >= 8);
    // In 3bpp high-half mode, physical indices 0..7 preview CGRAM slots 8..15
    // while slots 8..15 stay locked as non-addressable indices.
    const int cgram_idx =
        (!is_4bpp && half_offset >= 8 && i > 0 && i < 8) ? (i + 8) : i;
    ImVec4 col = row_colors[static_cast<size_t>(cgram_idx)];
    if (locked) {
      col.w = 0.28f;
    }

    gui::IdScope sw_scope(i);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 end(pos.x + swatch_sz, pos.y + swatch_sz);
    const bool clicked =
        ImGui::InvisibleButton("##CompSwatch", ImVec2(swatch_sz, swatch_sz));
    if (i == 0) {
      dl->AddRectFilled(pos, end,
                        ImGui::GetColorU32(gui::ConvertColorToImVec4(
                            theme.surface.Darker(0.1f))),
                        2.0f);
      dl->AddLine(pos, end,
                  ImGui::GetColorU32(gui::ConvertColorToImVec4(
                      theme.text_disabled.WithAlpha(0.7f))),
                  1.0f);
    } else {
      dl->AddRectFilled(pos, end, ImGui::ColorConvertFloat4ToU32(col), 2.0f);
    }
    if (locked) {
      dl->AddLine(pos, end,
                  ImGui::GetColorU32(
                      gui::ConvertColorToImVec4(theme.error.WithAlpha(0.86f))),
                  1.5f);
      dl->AddRect(pos, end,
                  ImGui::GetColorU32(
                      gui::ConvertColorToImVec4(theme.error.WithAlpha(0.70f))),
                  2.0f);
    } else if (paint_color_index_ == i) {
      dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                  sel_col, 2.0f, 2.0f, ImDrawFlags_None);
    } else {
      dl->AddRect(pos, end,
                  ImGui::GetColorU32(
                      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.70f))),
                  2.0f);
    }

    const std::string num = absl::StrFormat("%X", i);
    const float luma = 0.299f * col.x + 0.587f * col.y + 0.114f * col.z;
    const ImVec2 tsz = ImGui::CalcTextSize(num.c_str());
    const ImU32 dark_glyph = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.surface.Darker(0.65f)));
    const ImU32 light_glyph = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.text_primary.WithAlpha(0.92f)));
    dl->AddText(ImVec2(pos.x + (swatch_sz - tsz.x) * 0.5f,
                       pos.y + (swatch_sz - tsz.y) * 0.5f),
                locked ? ImGui::GetColorU32(gui::ConvertColorToImVec4(
                             theme.text_disabled.WithAlpha(0.70f)))
                       : (luma > 0.55f ? dark_glyph : light_glyph),
                num.c_str());
    if (clicked && !locked) {
      SetPaintColorIndex(static_cast<uint8_t>(i));
    }
    if (ImGui::IsItemHovered()) {
      if (locked) {
        ImGui::SetTooltip(
            "Index %d (locked in 3BPP — 3BPP stores 0–7; half-offset shifts to "
            "8–15)",
            i);
      } else {
        ImGui::SetTooltip("Index %d (0x%X)%s", i, i,
                          i == 0 ? " [Transparent]" : "");
      }
    }
  }

  ImGui::TextDisabled("%s", active_target.label.c_str());
}

absl::Status ObjectTileEditorPanel::CommitCompositePixelEdit(
    const std::vector<PixelIndexTarget>& targets,
    const std::map<uint16_t, std::vector<uint8_t>>& after_sheets,
    std::string description) {
  if (targets.empty()) {
    return absl::OkStatus();
  }
  const auto* room = GetActiveRoom();
  if (room != nullptr) {
    SyncPaintStateWithRoom(*room);
  }
  const uint8_t max_index = (paint_bpp_ == 4) ? 15 : 7;
  auto plan_or =
      PlanPixelIndexReplacement(paint_gfx_state_, targets, after_sheets,
                                std::move(description), max_index);
  if (!plan_or.ok()) {
    return plan_or.status();
  }
  if (plan_or->sheets.empty()) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(
      ApplyPixelIndexPlan(paint_gfx_state_, paint_undo_manager_, *plan_or));
  RefreshLoadedRoomsAfterSheetMutation();
  ClearActionStatus();
  return absl::OkStatus();
}

void ObjectTileEditorPanel::BeginCompositeStroke(
    const GraphicsEditContext& ctx) {
  (void)ctx;
  const auto* room = GetActiveRoom();
  if (room != nullptr) {
    SyncPaintStateWithRoom(*room);
  }
  stroke_masks_.clear();
  stroke_working_sheets_.clear();
  pre_stroke_room_overrides_ = room != nullptr
                                   ? room->graphics_sheet_overrides()
                                   : std::map<uint16_t, std::vector<uint8_t>>{};
  stroke_active_ = true;
  last_paint_pixel_ = {-1, -1};
}

void ObjectTileEditorPanel::PaintCompositeStrokePixel(
    const GraphicsEditContext& ctx, int px, int py, uint8_t color) {
  const auto* store = ActiveSheetStore(paint_gfx_state_);
  if (store == nullptr) {
    return;
  }
  const uint8_t max_index = (paint_bpp_ == 4) ? 15 : 7;
  const uint8_t clamped = std::min(color, max_index);

  auto apply_one = [&](int ix, int iy) {
    const auto m = ResolveCompositePixel(ctx, ix, iy);
    if (!m.has_value() || !store->HasSheet(m->sheet_id)) {
      return;
    }
    if (zelda3::GetGfxSheetStorageKind(m->sheet_id) ==
        zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      return;
    }
    auto [sheet_it, inserted] = stroke_working_sheets_.try_emplace(m->sheet_id);
    if (inserted) {
      const auto existing = store->Sheet(m->sheet_id);
      sheet_it->second.assign(existing.begin(), existing.end());
    }
    if (m->sheet_offset < sheet_it->second.size()) {
      sheet_it->second[m->sheet_offset] = clamped;
      stroke_masks_[{m->sheet_id, m->tile_index}] |=
          (uint64_t{1} << (m->src_y * 8 + m->src_x));
      active_paint_target_ = m->target_index;
    }
  };

  if (last_paint_pixel_.first < 0) {
    apply_one(px, py);
  } else {
    int x0 = last_paint_pixel_.first;
    int y0 = last_paint_pixel_.second;
    const int dx = std::abs(px - x0);
    const int dy = -std::abs(py - y0);
    const int sx = x0 < px ? 1 : -1;
    const int sy = y0 < py ? 1 : -1;
    int err = dx + dy;
    while (true) {
      apply_one(x0, y0);
      if (x0 == px && y0 == py) {
        break;
      }
      const int e2 = 2 * err;
      if (e2 >= dy) {
        err += dy;
        x0 += sx;
      }
      if (e2 <= dx) {
        err += dx;
        y0 += sy;
      }
    }
  }
  last_paint_pixel_ = {px, py};
  composite_dirty_ = true;

  if (auto* mut_room = GetMutableActiveRoom();
      mut_room != nullptr && !stroke_working_sheets_.empty()) {
    auto merged = pre_stroke_room_overrides_;
    for (const auto& [sid, pixels] : stroke_working_sheets_) {
      merged[sid] = pixels;
    }
    mut_room->SetGraphicsSheetOverrides(std::move(merged));
    mut_room->LoadRoomGraphics();
    mut_room->RenderRoomGraphics();
    if (on_tiles_applied_) {
      on_tiles_applied_();
    }
  }
}

void ObjectTileEditorPanel::EndCompositeStroke() {
  if (!stroke_active_) {
    return;
  }
  if (auto* mut_room = GetMutableActiveRoom()) {
    mut_room->SetGraphicsSheetOverrides(pre_stroke_room_overrides_);
  }

  std::vector<PixelIndexTarget> targets;
  targets.reserve(stroke_masks_.size());
  for (const auto& [key, mask] : stroke_masks_) {
    if (mask != 0) {
      targets.push_back(PixelIndexTarget{
          .sheet_id = key.first,
          .tile_index = key.second,
          .pixel_mask = mask,
          .hflip = false,
          .vflip = false,
      });
    }
  }
  const std::string desc = composite_tool_ == CompositePaintTool::kEraser
                               ? "Erase composite door/object pixels"
                               : "Paint composite door/object pixels";
  const auto status =
      CommitCompositePixelEdit(targets, stroke_working_sheets_, desc);
  if (!status.ok()) {
    SetActionStatus(ActionStatusTone::kError, std::string(status.message()));
  }

  stroke_active_ = false;
  last_paint_pixel_ = {-1, -1};
  stroke_masks_.clear();
  stroke_working_sheets_.clear();
  pre_stroke_room_overrides_.clear();
  composite_dirty_ = true;
}

absl::Status ObjectTileEditorPanel::ApplyCompositeFloodFill(
    const GraphicsEditContext& ctx, int start_px, int start_py,
    uint8_t replacement_color) {
  const auto* room = GetActiveRoom();
  if (room != nullptr) {
    SyncPaintStateWithRoom(*room);
  }
  const auto* store = ActiveSheetStore(paint_gfx_state_);
  if (store == nullptr) {
    return absl::FailedPreconditionError(
        "Graphics sheet store unavailable for flood fill");
  }
  const auto seed_map = ResolveCompositePixel(ctx, start_px, start_py);
  if (!seed_map.has_value() || !store->HasSheet(seed_map->sheet_id)) {
    return absl::OutOfRangeError("Flood fill outside editable tiles");
  }
  const uint8_t max_index = (paint_bpp_ == 4) ? 15 : 7;
  const uint8_t fill_color = std::min(replacement_color, max_index);
  const uint8_t seed_color =
      store->Sheet(seed_map->sheet_id)[seed_map->sheet_offset] & 0x0F;
  if (seed_color == fill_color) {
    return absl::OkStatus();
  }

  const int w = ctx.pattern_width;
  const int h = ctx.pattern_height;
  std::vector<uint8_t> visited(static_cast<size_t>(w) * h, 0);
  std::queue<std::pair<int, int>> frontier;
  frontier.push({start_px, start_py});
  visited[static_cast<size_t>(start_py) * w + start_px] = 1;

  std::map<std::pair<uint16_t, uint16_t>, uint64_t> masks;
  std::map<uint16_t, std::vector<uint8_t>> after_sheets;

  while (!frontier.empty()) {
    const auto [cx, cy] = frontier.front();
    frontier.pop();
    const auto m = ResolveCompositePixel(ctx, cx, cy);
    if (!m.has_value() || !store->HasSheet(m->sheet_id) ||
        zelda3::GetGfxSheetStorageKind(m->sheet_id) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      continue;
    }
    auto [sheet_it, inserted] = after_sheets.try_emplace(m->sheet_id);
    if (inserted) {
      const auto existing = store->Sheet(m->sheet_id);
      sheet_it->second.assign(existing.begin(), existing.end());
    }
    if ((sheet_it->second[m->sheet_offset] & 0x0F) != seed_color) {
      continue;
    }
    sheet_it->second[m->sheet_offset] = fill_color;
    masks[{m->sheet_id, m->tile_index}] |=
        (uint64_t{1} << (m->src_y * 8 + m->src_x));

    constexpr std::array<std::pair<int, int>, 4> kDirs = {
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    for (const auto& [dx, dy] : kDirs) {
      const int nx = cx + dx;
      const int ny = cy + dy;
      if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
        continue;
      }
      const size_t v_idx = static_cast<size_t>(ny) * w + nx;
      if (visited[v_idx]) {
        continue;
      }
      visited[v_idx] = 1;
      const auto nm = ResolveCompositePixel(ctx, nx, ny);
      if (!nm.has_value() || !store->HasSheet(nm->sheet_id)) {
        continue;
      }
      const uint8_t n_cur = store->Sheet(nm->sheet_id)[nm->sheet_offset] & 0x0F;
      if (n_cur == seed_color) {
        frontier.push({nx, ny});
      }
    }
  }

  std::vector<PixelIndexTarget> targets;
  for (const auto& [key, mask] : masks) {
    if (mask != 0) {
      targets.push_back(PixelIndexTarget{
          .sheet_id = key.first,
          .tile_index = key.second,
          .pixel_mask = mask,
          .hflip = false,
          .vflip = false,
      });
    }
  }
  return CommitCompositePixelEdit(targets, after_sheets,
                                  "Flood fill composite door/object pixels");
}

void ObjectTileEditorPanel::DrawCompositeCanvas(
    const GraphicsEditContext& ctx) {
  if (composite_dirty_) {
    RenderCompositePaintBitmap(ctx);
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const int w = std::max(8, ctx.pattern_width);
  const int h = std::max(8, ctx.pattern_height);
  const float canvas_w = w * composite_zoom_;
  const float canvas_h = h * composite_zoom_;

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float child_h = std::max(
      180.0f, std::min(canvas_h + 24.0f, std::max(220.0f, avail.y - 60.0f)));
  ImGui::BeginChild("##CompositePaintCanvas", ImVec2(0, child_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);

  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();

  // Checkerboard backdrop so index-0 transparent pixels stay clearly legible.
  const float checker = std::max(4.0f, composite_zoom_ * 0.5f);
  const ImU32 checker_dark = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.surface.Darker(0.15f)));
  const ImU32 checker_light = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.surface.Lighter(0.06f)));
  dl->AddRectFilled(origin, ImVec2(origin.x + canvas_w, origin.y + canvas_h),
                    checker_dark);
  dl->PushClipRect(origin, ImVec2(origin.x + canvas_w, origin.y + canvas_h),
                   true);
  int cy = 0;
  for (float y = origin.y; y < origin.y + canvas_h; y += checker, ++cy) {
    for (float x = origin.x + ((cy & 1) ? checker : 0.0f);
         x < origin.x + canvas_w; x += checker * 2.0f) {
      dl->AddRectFilled(ImVec2(x, y),
                        ImVec2(std::min(x + checker, origin.x + canvas_w),
                               std::min(y + checker, origin.y + canvas_h)),
                        checker_light);
    }
  }
  dl->PopClipRect();

  const bool show_ref_only = edit_mode_ == EditMode::kPlanArt && art_ &&
                             art_->fit && !art_->compare &&
                             !art_->overlay_reference;
  if (!show_ref_only) {
    if (composite_paint_bmp_.is_active() &&
        composite_paint_bmp_.texture() != nullptr) {
      dl->AddImage((ImTextureID)(intptr_t)composite_paint_bmp_.texture(),
                   origin, ImVec2(origin.x + canvas_w, origin.y + canvas_h),
                   ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
    } else if (composite_paint_bmp_.is_active()) {
      const auto& pixels = composite_paint_bmp_.vector();
      auto* surface = composite_paint_bmp_.surface();
      const auto* pal =
          surface ? platform::GetSurfacePalette(surface) : nullptr;
      for (int py = 0; py < h; ++py) {
        for (int px = 0; px < w; ++px) {
          const size_t i = static_cast<size_t>(py) * w + px;
          if (i >= pixels.size()) {
            continue;
          }
          const uint8_t pidx = pixels[i];
          if (!pal || pidx == 0 || pidx >= pal->ncolors) {
            continue;
          }
          const auto c = pal->colors[pidx];
          dl->AddRectFilled(
              ImVec2(origin.x + px * composite_zoom_,
                     origin.y + py * composite_zoom_),
              ImVec2(origin.x + (px + 1) * composite_zoom_,
                     origin.y + (py + 1) * composite_zoom_),
              IM_COL32(c.r, c.g, c.b, 255));  // yaze-lint: allow-color
        }
      }
    }
  }
  if (art_ && art_->fit && !art_->compare &&
      (show_ref_only ||
       (art_->overlay_reference && art_->reference_opacity > 0.0f))) {
    const auto& fit = *art_->fit;
    const auto& colors = art_->room_colors ? fit.mapped : fit.original;
    const uint8_t alpha =
        show_ref_only
            ? 255
            : static_cast<uint8_t>(std::lround(
                  std::clamp(art_->reference_opacity, 0.0f, 1.0f) * 255.0f));
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        if (!fit.indexed.indexed_pixels[y * w + x])
          continue;
        const auto& c = colors[y * w + x];
        const ImVec2 p(origin.x + x * composite_zoom_,
                       origin.y + y * composite_zoom_);
        dl->AddRectFilled(
            p, ImVec2(p.x + composite_zoom_, p.y + composite_zoom_),
            IM_COL32(c[0], c[1], c[2],
                     alpha));  // yaze-lint: allow-color (actual artwork RGB)
      }
  }

  ImGui::InvisibleButton(
      "##CompositePaintHit", ImVec2(canvas_w, canvas_h),
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  if (edit_mode_ == EditMode::kPlanArt) {
    if (ImGui::BeginDragDropTarget()) {
      const auto* drop =
          ImGui::AcceptDragDropPayload(gui::kDragPayloadCatalogArt);
      if (drop && drop->DataSize == sizeof(gui::CatalogArtDragPayload))
        art_->Pick(*static_cast<const gui::CatalogArtDragPayload*>(drop->Data));
      ImGui::EndDragDropTarget();
    }
    ImGui::EndChild();
    return;
  }
  HandleCompositeDragDrops(ctx);
  const bool hovered = ImGui::IsItemHovered();

  // Draw pixel grid when zoomed and 8x8 tile borders.
  if (composite_zoom_ >= 6.0f) {
    const ImU32 px_grid = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.text_primary.WithAlpha(0.10f)));
    for (int px = 1; px < w; ++px) {
      if ((px % 8) == 0) {
        continue;
      }
      const float x = origin.x + px * composite_zoom_;
      dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + canvas_h), px_grid);
    }
    for (int py = 1; py < h; ++py) {
      if ((py % 8) == 0) {
        continue;
      }
      const float y = origin.y + py * composite_zoom_;
      dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + canvas_w, y), px_grid);
    }
  }
  const ImU32 tile_grid = ImGui::GetColorU32(
      gui::ConvertColorToImVec4(theme.border.WithAlpha(0.55f)));
  for (int tx = 0; tx <= w / 8; ++tx) {
    const float x = origin.x + tx * 8 * composite_zoom_;
    dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + canvas_h), tile_grid);
  }
  for (int ty = 0; ty <= h / 8; ++ty) {
    const float y = origin.y + ty * 8 * composite_zoom_;
    dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + canvas_w, y), tile_grid);
  }

  // Interactive hover, shared Tile8 cell highlight, and painting tools.
  std::optional<CompositePixelMapping> hovered_map;
  int hovered_px = -1;
  int hovered_py = -1;
  if (hovered) {
    const ImVec2 mouse = ImGui::GetMousePos();
    hovered_px = static_cast<int>((mouse.x - origin.x) / composite_zoom_);
    hovered_py = static_cast<int>((mouse.y - origin.y) / composite_zoom_);
    hovered_map = ResolveCompositePixel(ctx, hovered_px, hovered_py);
  }

  if (hovered_map.has_value()) {
    int shared_cell_count = 0;
    const ImU32 shared_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.9f)));
    const ImU32 primary_col =
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.selection_primary));
    for (const auto& cell : ctx.pattern_cells) {
      if (cell.target >= ctx.targets.size()) {
        continue;
      }
      const auto& t = ctx.targets[cell.target];
      if (t.sheet_id == hovered_map->sheet_id &&
          t.tile_index == hovered_map->tile_index) {
        ++shared_cell_count;
        const ImVec2 cmin(origin.x + cell.x * 8 * composite_zoom_,
                          origin.y + cell.y * 8 * composite_zoom_);
        const ImVec2 cmax(cmin.x + 8 * composite_zoom_,
                          cmin.y + 8 * composite_zoom_);
        const bool is_hovered_cell =
            (cell.x == hovered_map->cell_x && cell.y == hovered_map->cell_y);
        dl->AddRect(cmin, cmax, is_hovered_cell ? primary_col : shared_col,
                    0.0f, is_hovered_cell ? 2.5f : 1.5f, ImDrawFlags_None);
      }
    }
    const ImVec2 pmin(origin.x + hovered_px * composite_zoom_,
                      origin.y + hovered_py * composite_zoom_);
    const ImVec2 pmax(pmin.x + composite_zoom_, pmin.y + composite_zoom_);
    dl->AddRect(pmin, pmax,
                ImGui::GetColorU32(gui::ConvertColorToImVec4(
                    theme.text_primary.WithAlpha(0.9f))),
                0.0f, 1.5f, ImDrawFlags_None);

    if (!stroke_active_) {
      uint8_t cur_val = 0;
      if (const auto* store = ActiveSheetStore(paint_gfx_state_);
          store != nullptr && store->HasSheet(hovered_map->sheet_id)) {
        cur_val =
            store->Sheet(hovered_map->sheet_id)[hovered_map->sheet_offset] &
            0x0F;
      }
      ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
      ImGui::Text("Px (%d,%d) -> Sheet $%02X Tile $%02X (%d,%d) %s%s",
                  hovered_px, hovered_py, hovered_map->sheet_id,
                  hovered_map->tile_index, hovered_map->src_x,
                  hovered_map->src_y, hovered_map->hflip ? "H" : "",
                  hovered_map->vflip ? "V" : "");
      ImGui::Text(
          "Color Index: %u%s", cur_val,
          shared_cell_count > 1
              ? absl::StrFormat("  |  Shared by %d cells", shared_cell_count)
                    .c_str()
              : "");
      ImGui::EndTooltip();
    }

    // Handle left-click / drag tool actions and right-click eyedropper.
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
         (composite_tool_ == CompositePaintTool::kEyedropper ||
          ImGui::GetIO().KeyAlt))) {
      active_paint_target_ = hovered_map->target_index;
      if (const auto* store = ActiveSheetStore(paint_gfx_state_);
          store != nullptr && store->HasSheet(hovered_map->sheet_id)) {
        const uint8_t picked =
            store->Sheet(hovered_map->sheet_id)[hovered_map->sheet_offset] &
            0x0F;
        SetPaintColorIndex(picked);
      }
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      active_paint_target_ = hovered_map->target_index;
      if (composite_tool_ == CompositePaintTool::kFill) {
        const auto st = ApplyCompositeFloodFill(ctx, hovered_px, hovered_py,
                                                paint_color_index_);
        if (!st.ok()) {
          SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
        }
      } else {
        BeginCompositeStroke(ctx);
        const uint8_t draw_col = composite_tool_ == CompositePaintTool::kEraser
                                     ? 0
                                     : paint_color_index_;
        PaintCompositeStrokePixel(ctx, hovered_px, hovered_py, draw_col);
      }
    } else if (stroke_active_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      const uint8_t draw_col = composite_tool_ == CompositePaintTool::kEraser
                                   ? 0
                                   : paint_color_index_;
      PaintCompositeStrokePixel(ctx, hovered_px, hovered_py, draw_col);
    }
  }

  if (stroke_active_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    EndCompositeStroke();
  }

  ImGui::EndChild();
}

std::string ObjectTileEditorPanel::PaintRestriction(
    const GraphicsEditContext& ctx) const {
  const auto* project = ContentRegistry::Context::current_project();
  const auto* room = GetActiveRoom();
  if (!project)
    return {};
  auto policy = core::BuildGfxSheetWritePolicy(*project);
  if (!policy.ok())
    return "Project graphics are read-only.";
  for (const auto& t : ctx.targets) {
    bool protected_tile =
        policy->reserved_sheets.contains(t.sheet_id) ||
        (room &&
         (stroke_active_ ? pre_stroke_room_overrides_.contains(t.sheet_id)
                         : room->HasGraphicsSheetOverride(t.sheet_id)));
    auto blocks = policy->reserved_blocks.find(t.sheet_id);
    if (blocks != policy->reserved_blocks.end()) {
      for (int block : blocks->second) {
        const auto tiles = zelda3::GfxSheetBlockTiles(block);
        protected_tile |=
            std::find(tiles.begin(), tiles.end(), t.tile_index) != tiles.end();
      }
    }
    if (protected_tile)
      return absl::StrFormat("Project-controlled art on sheet $%02X.",
                             t.sheet_id);
  }
  return {};
}

void ObjectTileEditorPanel::DrawPixelProposal(const GraphicsEditContext& ctx,
                                              const std::string& reason) {
  if (!art_)
    art_ = std::make_unique<ObjectArt>();
  auto& a = *art_;
  const int w = ctx.pattern_width, h = ctx.pattern_height;
  ImGui::TextWrapped(
      "%s Paint a proposal here, then copy it for review. Project art stays "
      "unchanged.",
      reason.c_str());
  if (w <= 0 || h <= 0 || w > 256 || h > 256 || !GetActiveRoom())
    return;
  std::string layout;
  for (const auto& c : ctx.pattern_cells)
    layout += absl::StrFormat("(%d,%d) %s%s%s\n", c.x, c.y,
                              ctx.targets.at(c.target).label,
                              c.hflip ? " H" : "", c.vflip ? " V" : "");
  if (!a.HasProposal() && !a.drawing)
    a.proposal.clear();
  if (!a.proposal.empty() &&
      (a.width != w || a.height != h ||
       (!a.proposal_layout.empty() && a.proposal_layout != layout))) {
    ImGui::TextWrapped(
        "Return to the original layout or discard the proposal.");
    if (ImGui::Button("Discard proposal"))
      a.ClearProposal();
    return;
  }
  a.proposal_layout = layout;
  if (a.proposal.empty()) {
    a.width = w;
    a.height = h;
    a.proposal.resize(w * h);
    const auto& gfx = GetActiveRoom()->get_gfx_buffer();
    const auto slots = GetActiveRoom()->blocks();
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        auto m = ResolveCompositePixel(ctx, x, y);
        if (!m)
          continue;
        for (int slot = 0; slot < 8; ++slot)
          if (slots[slot] == m->sheet_id) {
            a.proposal[y * w + x] = gfx[slot * 4096 + m->sheet_offset] & 7;
            break;
          }
      }
  }
  const auto& pal =
      ctx.targets[std::min(active_paint_target_, ctx.targets.size() - 1)]
          .palette;
  if (pal.size() < 8)
    return;
  for (int i = 0; i < 8; ++i) {
    ImGui::PushID(i);
    if (i)
      ImGui::SameLine();
    if (i == 0) {
      if (ImGui::Button("Erase"))
        a.pen = 0;
    } else if (ImGui::ColorButton(
                   "##ink", gui::ConvertSnesColorToImVec4(pal[i]),
                   ImGuiColorEditFlags_NoTooltip, ImVec2(22, 20)))
      a.pen = i;
    ImGui::PopID();
  }
  ImGui::SameLine();
  ImGui::Text("Index %d", a.pen);
  auto& io = ImGui::GetIO();
  const bool accel =
      (io.KeyCtrl || io.KeySuper) && !io.WantTextInput &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  if ((ImGui::Button("Undo") ||
       (accel && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z))) &&
      !a.past.empty()) {
    a.future.push_back(std::move(a.proposal));
    a.proposal = std::move(a.past.back());
    a.past.pop_back();
  }
  ImGui::SameLine();
  if ((ImGui::Button("Redo") ||
       (accel && (ImGui::IsKeyPressed(ImGuiKey_Y) ||
                  (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z))))) &&
      !a.future.empty()) {
    a.past.push_back(std::move(a.proposal));
    a.proposal = std::move(a.future.back());
    a.future.pop_back();
  }
  ImGui::SameLine();
  if (ImGui::Button("Copy pixel request")) {
    static constexpr char kHexDigits[] = "0123456789ABCDEF";
    std::string note = absl::StrFormat(
        "Proposed dungeon room $%03X object $%03X, %dx%d, 0 transparent. "
        "Preserve unrelated tiles. Check shared and mirrored uses.\n",
        current_room_id_, current_object_id_, w, h);
    if (current_layout_.is_wall_profile_override) {
      note += absl::StrFormat(
          "Wall profile override: #%u (Dungeons/Data/wall_profiles/).\n",
          current_layout_.wall_profile_id);
    }
    if (!reason.empty()) {
      note += absl::StrFormat("Restriction: %s (graphics allocation needed)\n",
                              reason);
    }
    if (a.fit) {
      note += absl::StrFormat(
          "Palette match: avg dRGB %.1f, max dRGB %d, %d/%d far (>60)%s\n",
          a.fit->mean_color_error, a.fit->max_color_error,
          a.fit->poorly_matched_pixels, a.fit->matched_opaque_pixels,
          a.fit->NeedsPaletteReview() ? " (palette work recommended)" : "");
      if (a.fit->shared_conflict) {
        note += "Mirrored/shared tile conflict: layout/code change needed.\n";
      }
    }
    note += a.proposal_origin;
    note += layout;
    for (int i = 0; i < w * h; ++i) {
      note += kHexDigits[a.proposal[i] & 0x0F];
      if ((i + 1) % w == 0)
        note += '\n';
    }
    ImGui::SetClipboardText(note.c_str());
  }
  const auto bg_patch = BuildBgSheetPatchProposal(
      ctx, a.proposal, GetActiveRoom()->get_gfx_buffer().data(),
      GetActiveRoom()->blocks(), current_room_id_, current_object_id_);
  ImGui::SameLine();
  {
    gui::DisabledScope disable_json(bg_patch.changed_tile_count == 0);
    if (ImGui::Button("Copy bg_sheets JSON")) {
      ImGui::SetClipboardText(bg_patch.json_text.c_str());
      SetActionStatus(
          bg_patch.conflicts.empty() ? ActionStatusTone::kSuccess
                                     : ActionStatusTone::kWarning,
          bg_patch.conflicts.empty()
              ? absl::StrFormat("Copied %d tile_8x8 patch(es) for "
                                "Data/graphics/dungeon_bg_sheets.json",
                                bg_patch.changed_tile_count)
              : absl::StrFormat("Copied %d tile_8x8 patch(es) with %zu mirror "
                                "conflict(s) — review before applying",
                                bg_patch.changed_tile_count,
                                bg_patch.conflicts.size()));
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Discard proposal")) {
    a.ClearProposal();
    return;
  }
  if (bg_patch.changed_tile_count > 0 || !bg_patch.conflicts.empty()) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    if (!bg_patch.conflicts.empty()) {
      std::string detail = bg_patch.conflicts[0];
      if (bg_patch.conflicts.size() > 1) {
        detail += ", " + bg_patch.conflicts[1];
      }
      if (bg_patch.conflicts.size() > 2) {
        detail +=
            absl::StrFormat(" (+%zu more)", bg_patch.conflicts.size() - 2);
      }
      gui::StyleColorGuard warn_guard(ImGuiCol_Text,
                                      gui::ConvertColorToImVec4(theme.warning));
      ImGui::TextWrapped("%d changed tile(s) · %zu mirror conflict(s): %s",
                         bg_patch.changed_tile_count, bg_patch.conflicts.size(),
                         detail.c_str());
    } else {
      ImGui::TextDisabled("%d changed tile(s) ready for dungeon_bg_sheets.json",
                          bg_patch.changed_tile_count);
    }
  }
  DrawReferenceOverlayControls();
  const float zoom = std::clamp(
      std::floor((ImGui::GetContentRegionAvail().x - 8) / w), 1.f, 12.f);
  const auto o = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(
      "##proposal", ImVec2(w * zoom, h * zoom),
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  if (ImGui::IsItemHovered()) {
    int x = std::clamp(int((io.MousePos.x - o.x) / zoom), 0, w - 1),
        y = std::clamp(int((io.MousePos.y - o.y) / zoom), 0, h - 1);
    if (auto m = ResolveCompositePixel(ctx, x, y)) {
      active_paint_target_ = m->target_index;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        a.pen = a.proposal[y * w + x];
      if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!a.drawing) {
          a.Checkpoint();
          a.last_x = x;
          a.last_y = y;
        }
        a.drawing = true;
        const int dx = x - a.last_x, dy = y - a.last_y;
        const int steps = std::max({1, std::abs(dx), std::abs(dy)});
        for (int i = 1; i <= steps; ++i) {
          const int u = a.last_x + std::lround(double(dx) * i / steps);
          const int v = a.last_y + std::lround(double(dy) * i / steps);
          if (ResolveCompositePixel(ctx, u, v))
            a.proposal[v * w + u] = a.pen;
        }
        a.last_x = x;
        a.last_y = y;
      }
    }
  }
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    a.drawing = false;
  auto* dl = ImGui::GetWindowDrawList();
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const auto m = ResolveCompositePixel(ctx, x, y);
      const auto v = a.proposal[y * w + x];
      ImU32 col = ImGui::GetColorU32((x + y) % 2 ? ImGuiCol_FrameBg
                                                 : ImGuiCol_WindowBg);
      if (m && v && v < ctx.targets[m->target_index].palette.size())
        col = ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(
            ctx.targets[m->target_index].palette[v]));
      dl->AddRectFilled({o.x + x * zoom, o.y + y * zoom},
                        {o.x + (x + 1) * zoom, o.y + (y + 1) * zoom}, col);
    }
  if (a.fit && a.overlay_reference && !a.compare &&
      a.reference_opacity > 0.0f) {
    const auto& fit = *a.fit;
    const auto& colors = a.room_colors ? fit.mapped : fit.original;
    const uint8_t alpha = static_cast<uint8_t>(
        std::lround(std::clamp(a.reference_opacity, 0.0f, 1.0f) * 255.0f));
    for (int y = 0; y < std::min(h, fit.indexed.height); ++y)
      for (int x = 0; x < std::min(w, fit.indexed.width); ++x) {
        if (!fit.indexed.indexed_pixels[y * fit.indexed.width + x])
          continue;
        const auto& c = colors[y * fit.indexed.width + x];
        dl->AddRectFilled(
            {o.x + x * zoom, o.y + y * zoom},
            {o.x + (x + 1) * zoom, o.y + (y + 1) * zoom},
            IM_COL32(c[0], c[1], c[2],
                     alpha));  // yaze-lint: allow-color (reference overlay)
      }
  }
}

void ObjectTileEditorPanel::DrawReferenceOverlayControls() {
  if (!art_ || !art_->fit) {
    return;
  }
  ImGui::Checkbox("Overlay reference", &art_->overlay_reference);
  if (art_->overlay_reference) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x,
                                     ImGui::GetFontSize() * 7.0f));
    ImGui::SliderFloat("##RefOpacity", &art_->reference_opacity, 0.0f, 1.0f,
                       "%.0f%%");
  }
}

absl::Status ObjectTileEditorPanel::ResolveLiveObjectEditContext(
    const std::array<uint8_t, 16>& expected_blocks,
    const std::vector<zelda3::ObjectTileLayout::Cell>& expected_cells,
    const zelda3::GameData* expected_owner, const GraphicsEditContext& snapshot,
    GraphicsEditContext& out) const {
  if (rooms_ == nullptr) {
    return absl::FailedPreconditionError("Room store is no longer available");
  }
  const auto* r = rooms_->GetIfLoaded(current_room_id_);
  if (r == nullptr) {
    return absl::FailedPreconditionError("Room is no longer loaded");
  }
  if (HasPendingTileWrites()) {
    return absl::FailedPreconditionError(
        "Apply or revert pending tile changes before applying art");
  }
  if (r->game_data() != expected_owner) {
    return absl::AbortedError("Room graphics owner changed after preview");
  }
  if (r->blocks() != expected_blocks) {
    return absl::AbortedError("Room graphics sheets changed after preview");
  }
  if (current_layout_.cells.size() != expected_cells.size()) {
    return absl::AbortedError("Object tile layout changed after preview");
  }
  for (size_t i = 0; i < expected_cells.size(); ++i) {
    const auto& cur = current_layout_.cells[i];
    const auto& exp = expected_cells[i];
    if (cur.rel_x != exp.rel_x || cur.rel_y != exp.rel_y ||
        gfx::TileInfoToWord(cur.tile_info) !=
            gfx::TileInfoToWord(exp.tile_info)) {
      return absl::AbortedError("Object tile layout changed after preview");
    }
  }
  out = snapshot;
  return absl::OkStatus();
}

void ObjectTileEditorPanel::DrawObjectArt() {
  if (!art_)
    art_ = std::make_unique<ObjectArt>();
  auto& draft = *art_;
  if (!draft.browser.default_attempted) {
    const auto* project = ContentRegistry::Context::current_project();
    if (project && !project->art_catalog_file.empty()) {
      draft.browser.project_art_catalog_path =
          project->GetAbsolutePath(project->art_catalog_file);
    }
  }
  const auto* room = GetActiveRoom();
  if (!room || !EnsureCompositeContext()) {
    ImGui::TextWrapped("Load this object's tiles to preview catalog art.");
    return;
  }
  const auto& ctx = *composite_context_;
  if (!ImGui::BeginTable("##ObjectArt", 2, ImGuiTableFlags_Resizable))
    return;
  ImGui::TableSetupColumn("Catalog", ImGuiTableColumnFlags_WidthStretch, 1.2f);
  ImGui::TableSetupColumn("Object", ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::BeginChild(
      "##ArtSource",
      ImVec2(0, std::max(260.f, ImGui::GetContentRegionAvail().y - 8)));
  gui::CatalogArtDragPayload pick{};
  DrawPlanningCatalog(draft.browser, &pick, CatalogDestination::kObject);
  if (pick.width > 0)
    draft.Pick(pick);
  ImGui::EndChild();
  ImGui::TableNextColumn();
  ImGui::Text("Object   %d x %d px", ctx.pattern_width, ctx.pattern_height);
  draft.fit.reset();
  if (draft.image) {
    const auto& p = draft.source;
    auto fit = FitObjectArt(ctx, *draft.image, {p.x, p.y, p.width, p.height});
    if (fit.ok())
      draft.fit = std::move(*fit);
    else
      draft.error = std::string(fit.status().message());
  }
  if (draft.fit) {
    ImGui::Checkbox("Room colors", &draft.room_colors);
    ImGui::SameLine();
    ImGui::Checkbox("Original only", &draft.compare);
    DrawReferenceOverlayControls();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const int far_pct = draft.fit->matched_opaque_pixels > 0
                            ? (draft.fit->poorly_matched_pixels * 100) /
                                  draft.fit->matched_opaque_pixels
                            : 0;
    const bool warn_pal = draft.fit->NeedsPaletteReview();
    ImGui::TextColored(gui::ConvertColorToImVec4(
                           warn_pal ? theme.warning : theme.text_secondary),
                       "Palette match: avg dRGB %.1f, max %d, %d%% far%s",
                       draft.fit->mean_color_error, draft.fit->max_color_error,
                       far_pct, warn_pal ? " (palette work suggested)" : "");
  } else {
    ImGui::TextWrapped("Choose a catalog crop to preview it here.");
  }
  const float old_zoom = composite_zoom_;
  composite_zoom_ =
      std::clamp(std::floor((ImGui::GetContentRegionAvail().x - 24) /
                            std::max(8, ctx.pattern_width)),
                 1.f, 12.f);
  DrawCompositeCanvas(ctx);
  composite_zoom_ = old_zoom;
  if (draft.image) {
    const auto& p = draft.source;
    ImGui::TextWrapped("%s  (%d x %d)", p.source_id, p.width, p.height);
    if (ImGui::Button("Copy art request")) {
      std::string note = absl::StrFormat(
          "Dungeon room $%03X object $%03X. Catalog %s asset %s, crop (%d,%d) "
          "%dx%d. "
          "Fit centered in %dx%d. Keep tile behavior and unrelated sheet uses. "
          "Check mirrored tiles and palette before applying.\n",
          current_room_id_, current_object_id_, p.catalog_path, p.source_id,
          p.x, p.y, p.width, p.height, ctx.pattern_width, ctx.pattern_height);
      if (current_layout_.is_wall_profile_override) {
        note += absl::StrFormat(
            "Wall profile override: #%u (Dungeons/Data/wall_profiles/).\n",
            current_layout_.wall_profile_id);
      }
      const auto req_restriction = PaintRestriction(ctx);
      if (!req_restriction.empty()) {
        note += absl::StrFormat(
            "Sheet restriction: %s (graphics allocation "
            "needed).\n",
            req_restriction);
      }
      if (draft.fit) {
        note += absl::StrFormat(
            "Palette match: avg dRGB %.1f, max dRGB %d, %d/%d far (>60)%s\n",
            draft.fit->mean_color_error, draft.fit->max_color_error,
            draft.fit->poorly_matched_pixels, draft.fit->matched_opaque_pixels,
            draft.fit->NeedsPaletteReview() ? " (palette work recommended)"
                                            : "");
        if (draft.fit->shared_conflict) {
          note += "Mirrored/shared tile conflict: layout/code change needed.\n";
        }
      }
      for (const auto& c : ctx.pattern_cells)
        note += absl::StrFormat("(%d,%d) %s%s%s\n", c.x, c.y,
                                ctx.targets.at(c.target).label,
                                c.hflip ? " H" : "", c.vflip ? " V" : "");
      ImGui::SetClipboardText(note.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard preview")) {
      draft.image.reset();
      draft.fit.reset();
      draft.error.clear();
    }
  }
  if (draft.fit) {
    const auto restriction = PaintRestriction(ctx);
    if (!draft.fit->can_apply || !draft.fit->has_colors ||
        room->rendered_palette().size() < 128) {
      ImGui::TextWrapped(
          "Palette or tiles unresolved. Copy the request for review.");
    } else if (!restriction.empty()) {
      ImGui::TextWrapped("%s Only a proposal can be made here.",
                         restriction.c_str());
      if (draft.HasProposal()) {
        ImGui::TextWrapped(
            "Discard the current pixel proposal before replacing it.");
      } else if (ImGui::Button("Paint this in Pixels") &&
                 draft.VerifySource()) {
        draft.width = ctx.pattern_width;
        draft.height = ctx.pattern_height;
        draft.proposal = draft.fit->indexed.indexed_pixels;
        const auto& p = draft.source;
        draft.proposal_origin = absl::StrFormat(
            "Catalog %s, source %s, crop (%d,%d) %dx%d.\n", p.catalog_path,
            p.source_id, p.x, p.y, p.width, p.height);
        edit_mode_ = EditMode::kCompositePixelPaint;
      }
    } else if (draft.fit->shared_conflict) {
      ImGui::TextWrapped(
          "This design needs different pixels on a reused or mirrored tile. "
          "Copy the request to change the layout.");
    } else if (current_layout_.HasModifications()) {
      ImGui::TextWrapped(
          "Apply the pending tile layout before changing pixels.");
    } else if (!ActiveSheetStore(paint_gfx_state_) || !CanSavePaint(ctx)) {
      ImGui::TextWrapped(
          "Apply requires the original room sheet in the active graphics "
          "session.");
    } else if (draft.room_colors && !draft.compare) {
      ImGui::TextWrapped(
          "Uses existing room colors. Shared tiles change everywhere.");
      if (ImGui::Button("Apply to shared pixels") && draft.VerifySource()) {
        auto source = ctx;
        const auto expected_blocks = room->blocks();
        const auto expected_cells = current_layout_.cells;
        const auto* expected_owner = room->game_data();
        source.resolve_live_source = [this, expected_blocks, expected_cells,
                                      expected_owner,
                                      ctx](GraphicsEditContext& out) {
          return ResolveLiveObjectEditContext(expected_blocks, expected_cells,
                                              expected_owner, ctx, out);
        };
        paint_gfx_state_.source_context = std::move(source);
        ++paint_gfx_state_.source_context_revision;
        auto plan = PlanCatalogObjectTransfer(
            paint_gfx_state_, draft.fit->indexed,
            {0, 0, ctx.pattern_width, ctx.pattern_height});
        auto status = plan.status();
        if (plan.ok())
          status =
              ApplyPixelIndexPlan(paint_gfx_state_, paint_undo_manager_, *plan);
        paint_gfx_state_.source_context.reset();
        if (status.ok()) {
          RefreshLoadedRoomsAfterSheetMutation();
          draft.image.reset();
          draft.fit.reset();
          draft.error.clear();
          edit_mode_ = EditMode::kCompositePixelPaint;
          SetActionStatus(ActionStatusTone::kSuccess,
                          "Art applied. Undo restores the sheet.");
        } else {
          draft.error = std::string(status.message());
        }
      }
    }
  }
  if (!draft.error.empty())
    ImGui::TextWrapped("%s", draft.error.c_str());
  ImGui::EndTable();
}

void ObjectTileEditorPanel::DrawCompositePixelPaint() {
  const GraphicsEditContext& ctx = *composite_context_;

  // Tool & zoom & Undo/Redo bar
  auto draw_tool_btn = [&](const char* label, CompositePaintTool tool,
                           const char* tip) {
    const bool active = (composite_tool_ == tool);
    std::optional<gui::StyleColorGuard> guard;
    if (active) {
      guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (ImGui::SmallButton(label)) {
      composite_tool_ = tool;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tip);
    }
  };
  draw_tool_btn(ICON_MD_EDIT " Pencil", CompositePaintTool::kPencil,
                "Paint pixels directly into the underlying sheet");
  ImGui::SameLine();
  draw_tool_btn(ICON_MD_AUTO_FIX_HIGH " Eraser", CompositePaintTool::kEraser,
                "Erase pixels to index 0 (transparent)");
  ImGui::SameLine();
  draw_tool_btn(ICON_MD_COLORIZE " Eyedropper", CompositePaintTool::kEyedropper,
                "Pick color index from canvas (or Right-Click / Alt+Click)");
  ImGui::SameLine();
  draw_tool_btn(ICON_MD_FORMAT_COLOR_FILL " Fill", CompositePaintTool::kFill,
                "Flood fill contiguous matching pixels in composite");
  ImGui::SameLine();

  if (ImGui::SmallButton("-##CompZoomOut")) {
    composite_zoom_ = std::max(2.0f, composite_zoom_ - 2.0f);
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%.0fx", composite_zoom_);
  ImGui::SameLine();
  if (ImGui::SmallButton("+##CompZoomIn")) {
    composite_zoom_ = std::min(24.0f, composite_zoom_ + 2.0f);
  }
  ImGui::SameLine();
  {
    gui::DisabledScope dis_undo(stroke_active_ ||
                                !paint_undo_manager_.CanUndo());
    if (ImGui::SmallButton(ICON_MD_UNDO " Undo##CompUndo")) {
      const auto st = paint_undo_manager_.Undo();
      if (st.ok()) {
        RefreshLoadedRoomsAfterSheetMutation();
      } else {
        SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
      }
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope dis_redo(stroke_active_ ||
                                !paint_undo_manager_.CanRedo());
    if (ImGui::SmallButton(ICON_MD_REDO " Redo##CompRedo")) {
      const auto st = paint_undo_manager_.Redo();
      if (st.ok()) {
        RefreshLoadedRoomsAfterSheetMutation();
      } else {
        SetActionStatus(ActionStatusTone::kError, std::string(st.message()));
      }
    }
  }

  ImGui::Separator();
  DrawReferenceOverlayControls();
  DrawCompositePaletteStrip(ctx);
  ImGui::Separator();
  DrawCompositeCanvas(ctx);
}

}  // namespace editor
}  // namespace yaze
