#include "app/editor/dungeon/dungeon_editor_v2.h"

#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "util/macro.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {
namespace {

class ExpandedRoomAction final : public UndoAction {
 public:
  ExpandedRoomAction(std::string description,
                     std::function<absl::Status(bool)> apply)
      : description_(std::move(description)), apply_(std::move(apply)) {}
  absl::Status Undo() override { return apply_(true); }
  absl::Status Redo() override { return apply_(false); }
  std::string Description() const override { return description_; }

 private:
  std::string description_;
  std::function<absl::Status(bool)> apply_;
};

class RoomMetadataAction final : public UndoAction {
 public:
  using Snapshot = zelda3::Room::MetadataSnapshot;
  using States = std::vector<std::pair<int, Snapshot>>;
  using Restore = std::function<absl::Status(const States&)>;
  RoomMetadataAction(States before, States after, Restore restore)
      : before_(std::move(before)),
        after_(std::move(after)),
        restore_(std::move(restore)) {}
  absl::Status Undo() override { return restore_(before_); }
  absl::Status Redo() override { return restore_(after_); }
  std::string Description() const override {
    if (before_.size() == 1) {
      return absl::StrFormat("Edit room %03X properties",
                             before_.front().first);
    }
    return absl::StrFormat("Edit properties in %zu rooms", before_.size());
  }
  size_t MemoryUsage() const override {
    size_t bytes =
        (before_.size() + after_.size()) * sizeof(States::value_type);
    for (const auto* states : {&before_, &after_}) {
      for (const auto& [id, snapshot] : *states) {
        bytes += snapshot.layer_merging.Name.capacity();
      }
    }
    return bytes;
  }

 private:
  States before_, after_;
  Restore restore_;
};

}  // namespace

absl::Status DungeonEditorV2::ApplyExpandedRoomPatch(
    int room, zelda3::SplitRoomPatch patch, std::string description) {
  auto apply = [this, room, owner = rom_,
                patch = std::move(patch)](bool undo) -> absl::Status {
    if (!owner || owner != rom_)
      return absl::FailedPreconditionError(
          "Room belongs to a different ROM session");
    // Split commands write the ROM directly. On an authoring ROM the canvas
    // may hold room models too; a later Save would overwrite these bytes with
    // a stale model, so require the canvas edits to be saved first.
    if (HasPendingRoomChanges())
      return absl::FailedPreconditionError(
          "Save or undo room edits before changing expanded rooms");
    if (const auto* project = dependencies_.project) {
      if (project->rom_metadata.write_policy ==
          project::RomWritePolicy::kReadOnly)
        return absl::PermissionDeniedError("Project ROM is read-only");
      if (!project->hack_manifest_file.empty() &&
          !project->hack_manifest.loaded())
        return absl::FailedPreconditionError(
            "Project hack manifest is unavailable");
      if (project->hack_manifest.loaded()) {
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (const auto& w : patch.writes)
          ranges.emplace_back(w.pc, w.pc + w.after.size());
        RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
            project->hack_manifest, project->rom_metadata.write_policy, ranges,
            "expanded dungeon rooms", "DungeonEditorV2",
            dependencies_.toast_manager));
      }
    }
    RETURN_IF_ERROR(patch.Apply(*owner, undo));
    if (auto* loaded = rooms_.GetIfLoaded(room)) {
      loaded->LoadObjects();
      loaded->MarkGraphicsDirty();
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(false));
  undo_manager_.Push(std::make_unique<ExpandedRoomAction>(
      std::move(description), std::move(apply)));
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::CreateExpandedRoom(int room) {
  if (!rom_)
    return absl::FailedPreconditionError("No ROM loaded");
  const auto& flags = core::FeatureFlags::get().dungeon;
  if (!flags.kSaveRoomHeaders || !flags.kSaveObjects)
    return absl::FailedPreconditionError(
        "Enable Save Objects and Save Room Headers to create a room");
  if (dependencies_.project) {
    const auto& registry =
        dependencies_.project->hack_manifest.project_registry();
    for (const auto& dungeon : registry.dungeons)
      for (const auto& entry : dungeon.rooms)
        if (entry.id == room)
          return absl::FailedPreconditionError(
              absl::StrCat("Room already belongs to ", dungeon.name));
  }
  ASSIGN_OR_RETURN(auto patch, zelda3::PlanSplitRoomCreation(*rom_, room));
  return ApplyExpandedRoomPatch(room, std::move(patch),
                                absl::StrFormat("Create room $%03X", room));
}

absl::Status DungeonEditorV2::PlaceExpandedRoomObject(
    int room, zelda3::SplitRoomObjectPlacement object) {
  if (!rom_)
    return absl::FailedPreconditionError("No ROM loaded");
  if (!core::FeatureFlags::get().dungeon.kSaveObjects)
    return absl::FailedPreconditionError(
        "Enable Save Objects to edit expanded room objects");
  ASSIGN_OR_RETURN(auto patch,
                   zelda3::PlanSplitRoomObjectPlacement(*rom_, room, object));
  return ApplyExpandedRoomPatch(
      room, std::move(patch),
      absl::StrFormat("Place object in room $%03X", room));
}

absl::Status DungeonEditorV2::EditRoomMetadata(int room_id,
                                               const RoomMetadataEdit& edit) {
  return EditRoomMetadataBatch({{room_id, edit}});
}

absl::Status DungeonEditorV2::EditRoomMetadataBatch(
    const std::vector<RoomMetadataRequest>& requests) {
  std::map<int, std::vector<RoomMetadataEdit>> room_edits;
  for (const auto& request : requests) {
    RETURN_IF_ERROR(ValidateRoomMetadataEdit(request.edit));
    const auto* room = rooms_.GetIfLoaded(request.room_id);
    if (!room || room->rom() != rom_) {
      return absl::FailedPreconditionError("Room properties are not loaded");
    }
    room_edits[request.room_id].push_back(request.edit);
  }

  RoomMetadataAction::States before;
  RoomMetadataAction::States after;
  // Reuse the same model setters for planning, with no ROM or render resources.
  // In particular, a batch may change a field and then restore its original
  // value. Plan the final state before dirtying any real room or its history.
  zelda3::Room staged;
  for (const auto& [room_id, edits] : room_edits) {
    const auto original =
        rooms_.GetIfLoaded(room_id)->CaptureMetadataSnapshot();
    staged.RestoreMetadataSnapshot(original);
    for (const auto& edit : edits) {
      RETURN_IF_ERROR(ApplyRoomMetadataEdit(staged, edit));
    }
    auto planned = staged.CaptureMetadataSnapshot();
    if (original != planned) {
      before.emplace_back(room_id, original);
      after.emplace_back(room_id, std::move(planned));
    }
  }
  if (before.empty()) {
    return absl::OkStatus();
  }
  FinalizePendingUndoActions();
  RETURN_IF_ERROR(RestoreRoomMetadataBatch(after));
  undo_manager_.Push(std::make_unique<RoomMetadataAction>(
      std::move(before), std::move(after),
      [this](const RoomMetadataAction::States& states) {
        return RestoreRoomMetadataBatch(states);
      }));
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::RestoreRoomMetadataBatch(
    const std::vector<std::pair<int, zelda3::Room::MetadataSnapshot>>& states) {
  for (const auto& [room_id, snapshot] : states) {
    const auto* room = rooms_.GetIfLoaded(room_id);
    if (!room || room->rom() != rom_) {
      return absl::FailedPreconditionError("Room properties are not loaded");
    }
  }
  for (const auto& [room_id, snapshot] : states) {
    rooms_.GetIfLoaded(room_id)->RestoreMetadataSnapshot(snapshot);
  }
  for (const auto& [room_id, snapshot] : states) {
    RefreshRoomMetadataViews(room_id);
  }
  // Refresh only the edited room, even when undo targets an offscreen room.
  undo_restore_triggered_ping_ = true;
  return absl::OkStatus();
}

void DungeonEditorV2::RefreshRoomMetadataViews(int room_id) {
  auto* room = rooms_.GetIfLoaded(room_id);
  if (!room) {
    return;
  }
  if (room_tag_editor_panel_) {
    room_tag_editor_panel_->InvalidateUsageCache();
  }

  // A destination edit can change a graph centered on any neighboring room.
  // Update existing viewers only: undo must not create a viewer or navigate.
  auto refresh_viewer = [&](DungeonCanvasViewer* viewer, bool is_target) {
    if (!viewer) {
      return;
    }
    viewer->InvalidateConnectedRoomGraph();
    if (!is_target) {
      return;
    }
    const int palette_id = room->ResolveDungeonPaletteId();
    viewer->SetCurrentPaletteId(palette_id);
    if (game_data_) {
      const gfx::SnesPalette active_pal = room->ResolveActiveDungeonPalette();
      if (!active_pal.empty()) {
        viewer->SetCurrentPaletteGroup(
            zelda3::BuildDungeonRenderPaletteGroupFromGameData(active_pal,
                                                               game_data_),
            /*force_refresh=*/true);
      } else if (palette_id >= 0 &&
                 palette_id <
                     static_cast<int>(
                         game_data_->palette_groups.dungeon_main.size())) {
        viewer->SetCurrentPaletteGroup(
            zelda3::BuildDungeonRenderPaletteGroupFromGameData(
                game_data_->palette_groups.dungeon_main[palette_id],
                game_data_),
            /*force_refresh=*/true);
      }
    }
    viewer->TriggerChangePing();
  };
  room_viewers_.ForEach(
      [&](int id, std::unique_ptr<DungeonCanvasViewer>& viewer) {
        refresh_viewer(viewer.get(), id == room_id);
      });
  for (auto* viewer :
       {workbench_viewer_.get(), workbench_compare_viewer_.get()}) {
    const auto* ctx = viewer ? viewer->object_interaction()
                                   .entity_coordinator()
                                   .tile_handler()
                                   .context()
                             : nullptr;
    refresh_viewer(viewer, ctx && ctx->current_room_id == room_id);
  }

  if (current_room_id_ != room_id) {
    return;
  }
  current_palette_id_ = room->ResolveDungeonPaletteId();
  current_palette_group_id_ = current_palette_id_;
  palette_editor_.SetCurrentPaletteId(current_palette_id_);
  if (!game_data_) {
    return;
  }
  const gfx::SnesPalette active_pal = room->ResolveActiveDungeonPalette();
  if (!active_pal.empty()) {
    current_palette_ = active_pal;
  } else if (current_palette_id_ >= 0 &&
             current_palette_id_ <
                 static_cast<int>(
                     game_data_->palette_groups.dungeon_main.size())) {
    current_palette_ =
        game_data_->palette_groups.dungeon_main[current_palette_id_];
  } else {
    return;
  }
  current_palette_group_ = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
      current_palette_, game_data_);
  if (object_selector_panel_) {
    object_selector_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (room_graphics_panel_) {
    room_graphics_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (object_tile_editor_panel_) {
    object_tile_editor_panel_->SetCurrentPaletteGroupForRoom(
        room_id, current_palette_group_);
  }
}

}  // namespace yaze::editor
