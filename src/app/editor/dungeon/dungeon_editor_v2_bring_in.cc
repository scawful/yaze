// Reads another copy of the project through DungeonEditorV2, and shows its
// version of a room beside the open one.
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"

namespace yaze::editor {

// Detached rooms: nothing here reaches rooms_, history or a save.
struct DungeonRoomReview {
  DungeonRoomReviewProvider provider;
  std::unique_ptr<DungeonRoomStore> rooms;
  std::unique_ptr<DungeonCanvasViewer> viewer;
  int room_id = -1;
  const DungeonRoomDocument* shown = nullptr;

  void Drop() {
    // The viewer borrows the rooms.
    viewer.reset();
    rooms.reset();
    room_id = -1;
    shown = nullptr;
  }
};

void DungeonEditorV2::PrepareForReading(const DungeonEditorV2& like) {
  dependencies_.project = like.dependencies_.project;
  ReloadWaterFillZones();
  // An imported legacy zone is marked for saving. Nothing here is saved, and a
  // pending room would refuse to finish loading.
  rooms_.ForEachMaterialized(
      [](int, zelda3::Room& room) { room.ClearWaterFillDirty(); });
}

UndoManager DungeonEditorV2::TakeUndoHistory() {
  FinalizePendingUndoActions();
  return std::exchange(undo_manager_, UndoManager());
}

void DungeonEditorV2::RestoreUndoHistory(UndoManager history) {
  undo_manager_ = std::move(history);
}

void DungeonEditorV2::SetRoomReview(DungeonRoomReviewProvider provider,
                                    std::string label) {
  if (!provider) {
    if (workbench_panel_)
      workbench_panel_->SetReviewViewerProvider({}, {});
    room_review_.reset();
    return;
  }
  room_review_ = std::make_shared<DungeonRoomReview>();
  room_review_->provider = std::move(provider);
  if (workbench_panel_) {
    workbench_panel_->SetReviewViewerProvider(
        [this](int room_id) { return GetRoomReviewViewer(room_id); },
        std::move(label));
  }
}

void DungeonEditorV2::DropRoomReviewCache() {
  if (room_review_)
    room_review_->Drop();
}

DungeonCanvasViewer* DungeonEditorV2::GetRoomReviewViewer(int room_id) {
  if (!room_review_ || !rom_ || !rom_->is_loaded() || !IsValidRoomId(room_id))
    return nullptr;
  auto& review = *room_review_;
  const auto* document = review.provider(room_id);
  if (!document)
    return nullptr;
  if (review.room_id != room_id || review.shown != document || !review.viewer) {
    review.Drop();
    review.rooms = std::make_unique<DungeonRoomStore>(rom_, game_data_);
    auto copy =
        zelda3::LoadRoomFromRom(rom_, room_id, expanded_entity_catalog());
    copy.SetGameData(game_data_);
    ApplyDungeonRoomDocument(copy, *document);
    copy.SetLoaded(true);
    (*review.rooms)[room_id] = std::move(copy);
    review.viewer = std::make_unique<DungeonCanvasViewer>(rom_);
    review.viewer->SetCompactHeaderMode(true);
    review.viewer->SetRoomDetailsExpanded(false);
    review.viewer->SetHeaderHiddenMetadataHudVisible(false);
    review.room_id = room_id;
    review.shown = document;
  }
  auto* viewer = review.viewer.get();
  RefreshViewerRuntimeContext(viewer, room_id, /*rebind_project=*/false,
                              review.rooms.get());
  viewer->SetObjectInteractionEnabled(false);
  viewer->SetHeaderReadOnly(true);
  viewer->SetHeaderVisible(false);
  return viewer;
}

}  // namespace yaze::editor
