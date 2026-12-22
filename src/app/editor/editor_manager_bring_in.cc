#include "app/editor/editor_manager_bring_in.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/editor_manager.h"
#include "app/editor/editor_manager_bring_in_models.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/system/session/pending_rom_model_changes.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {
void EditorManager::LoadBringInRooms(const std::vector<uint8_t>* base,
                                     const std::vector<uint8_t>& theirs,
                                     const std::string& label,
                                     BringInPage& page) {
  const auto load = [&]() -> absl::Status {
    RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kDungeon));
    auto* editor = DungeonEditorOf(GetCurrentEditorSet());
    if (!editor)
      return absl::FailedPreconditionError("The dungeon editor is not open");
    ASSIGN_OR_RETURN(page.rooms, DungeonBringIn::Load(base, theirs, *editor));
    ShowTheirRooms(label, page);
    return absl::OkStatus();
  };
  if (const auto status = load(); !status.ok())
    page.unavailable = std::string(status.message());
}

void EditorManager::LoadBringInMaps(const std::vector<uint8_t>* base,
                                    const std::vector<uint8_t>& theirs,
                                    BringInPage& page) {
  const auto load = [&]() -> absl::Status {
    RETURN_IF_ERROR(EnsureEditorAssetsLoaded(EditorType::kOverworld));
    auto* editor = OverworldEditorOf(GetCurrentEditorSet());
    if (!editor)
      return absl::FailedPreconditionError("The overworld editor is not open");
    ASSIGN_OR_RETURN(page.maps, OverworldBringIn::Load(base, theirs, *editor));
    // The canvas shares ownership, so it can never outlive what it shows.
    editor->SetMapReview(
        [maps = page.maps](int map_id) { return maps->Find(map_id); });
    return absl::OkStatus();
  };
  if (const auto status = load(); !status.ok())
    page.maps_unavailable = std::string(status.message());
}

void EditorManager::DrawBringInMaps(BringInPage& page, bool same_session) {
  if (!page.maps) {
    ImGui::TextWrapped("%s", page.maps_unavailable.c_str());
    return;
  }
  auto* editor =
      same_session ? OverworldEditorOf(GetCurrentEditorSet()) : nullptr;
  MapModel model(
      *page.maps, editor,
      [this](int map_id) {
        return BringInItemName(EditorType::kOverworld, map_id);
      },
      [this](int map_id) { ShowBringInItem(EditorType::kOverworld, map_id); },
      [this, &page]() { return SaveBringInRestorePoint(page); });
  page.maps_view.Draw(model);
  if (editor)
    editor->ReviewMap(page.maps_view.selected());
}

void EditorManager::ShowTheirRooms(const std::string& label,
                                   BringInPage& page) {
  auto* editor = DungeonEditorOf(GetCurrentEditorSet());
  if (!editor || !page.rooms)
    return;
  // The provider shares ownership, so the canvas can never outlive the rooms
  // it shows.
  editor->SetRoomReview(
      [rooms = page.rooms](int room_id) -> const DungeonRoomDocument* {
        const auto* room = rooms->Find(room_id);
        return room && room->theirs ? &*room->theirs : nullptr;
      },
      label);
}

absl::Status EditorManager::MoveOntoSavedFile() {
  const auto page = SavedFileChangesPage();
  if (!page || !page->rooms || rom_lifecycle_.HasPendingRomSave())
    return absl::OkStatus();
  auto* session = session_coordinator_->GetActiveRomSession();
  const std::string path = session->rom.filename();
  if (!HasExternalRomConflictForDestination(path) ||
      IsExternalRomOverwriteApprovedForDisk(path)) {
    return absl::OkStatus();
  }
  auto* editor = DungeonEditorOf(&session->editors);
  if (!editor)
    return absl::OkStatus();

  Rom theirs;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&theirs, path));
  if (ComputeRomFileBytesSha256(theirs) != page->disk_sha256) {
    RETURN_IF_ERROR(OpenSavedFileChanges());
    return absl::FailedPreconditionError(
        "The file changed again. Check the new room list, then save. Nothing "
        "was saved.");
  }
  if (session->rom.dirty() || session->backup_restore_pending ||
      session->project_dirty ||
      HasPendingRomModelChangesOutsideDungeon(*session) ||
      session->editors.HasPendingBuildProjectDraftChanges() ||
      editor->HasPendingChangesOutsideRooms() ||
      editor->HasPendingRoomSwapOwnership()) {
    return absl::FailedPreconditionError(
        "Only room edits can join the changed file so far, and this project "
        "has other unsaved edits. Undo those, or choose Keep my edits to save "
        "over the file. Nothing was saved.");
  }
  auto keep = page->rooms->PlanMoveOnto(theirs.vector(), *editor);
  if (!keep.ok()) {
    RETURN_IF_ERROR(OpenSavedFileChanges());
    return keep.status();
  }
  const int left_alone = page->rooms->Count(BringInState::kReady);

  // Loading a ROM rebuilds every room and clears history. Hold both in case
  // this has to be backed out.
  ASSIGN_OR_RETURN(const auto unsaved, CaptureUnsavedRooms(*editor));
  Rom previous = session->rom;
  const std::string previous_sha256 = session->rom_baseline->backing_sha256;
  auto history = editor->TakeUndoHistory();
  const auto put_back = [editor](const std::vector<RoomToKeep>& rooms) {
    absl::Status first;
    for (const auto& room : rooms)
      first.Update(
          editor->ReapplyRoom(room.room_id, room.document, room.domains));
    return first;
  };
  absl::Status status =
      ReloadExternalRomNowImpl(RomReloadMode::kUnsavedRoomsHeld);
  if (status.ok()) {
    status = put_back(*keep);
    if (!status.ok()) {
      const absl::Status restored =
          ReplaceActiveSessionRom(std::move(previous), path);
      if (!restored.ok())
        LOG_ERROR("EditorManager", "Could not return to the open ROM: %s",
                  std::string(restored.message()).c_str());
      session->rom_baseline->backing_sha256 = previous_sha256;
    }
  }
  if (!status.ok()) {
    const absl::Status restored = put_back(unsaved);
    editor->RestoreUndoHistory(std::move(history));
    return absl::Status(
        status.code(),
        absl::StrCat("Nothing was saved: ", status.message(),
                     restored.ok() ? ""
                                   : ". Some unsaved rooms could not be put "
                                     "back; check them before saving"));
  }
  // Older steps hold whole rooms from before their changes, so undoing one
  // could drop their work. Each kept room is one step back to their version.
  if (left_alone > 0) {
    toast_manager_.Show(
        absl::StrFormat("%d changed room%s you left alone stay%s as saved in "
                        "the file",
                        left_alone, left_alone == 1 ? "" : "s",
                        left_alone == 1 ? "s" : ""),
        ToastType::kInfo);
  }
  return absl::OkStatus();
}

void EditorManager::EndBringIn(size_t session_id) {
  if (!session_coordinator_)
    return;
  for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
    auto* session =
        static_cast<RomSession*>(session_coordinator_->GetSession(i));
    if (session && session->session_id() == session_id) {
      if (auto* editor = DungeonEditorOf(&session->editors))
        editor->SetRoomReview({}, {});
      if (auto* editor = OverworldEditorOf(&session->editors))
        editor->SetMapReview({});
    }
  }
}

void EditorManager::DrawBringInRooms(BringInPage& page, bool same_session) {
  if (!page.rooms) {
    ImGui::TextWrapped("%s", page.unavailable.c_str());
    return;
  }
  RoomModel model(
      *page.rooms,
      same_session ? DungeonEditorOf(GetCurrentEditorSet()) : nullptr,
      [this](int room_id) {
        return BringInItemName(EditorType::kDungeon, room_id);
      },
      [this](int room_id) { ShowBringInItem(EditorType::kDungeon, room_id); },
      [this, &page]() { return SaveBringInRestorePoint(page); });
  page.rooms_view.Draw(model);
  if (!page.disk_sha256.empty())
    ImGui::TextDisabled("%s", tr("Save keeps everything else in the file."));
}

std::string EditorManager::BringInItemName(EditorType type, int id) const {
  return type == EditorType::kDungeon
             ? absl::StrFormat(
                   "$%03X %s", id,
                   dungeon_project_labels::GetRoomLabel(&current_project_, id))
             : absl::StrFormat("$%02X %s", id,
                               zelda3::GetOverworldMapLabel(id));
}

void EditorManager::ShowBringInItem(EditorType type, int id) {
  // Switching editors rebuilds windows, so it waits for the end of the frame.
  QueueDeferredAction([this, type, id]() {
    auto* editors = GetCurrentEditorSet();
    if (type == EditorType::kOverworld) {
      if (auto* editor = OverworldEditorOf(editors)) {
        SwitchToEditor(type, /*force_visible=*/true, /*from_dialog=*/true);
        editor->JumpToMap(id);
      }
    } else if (auto* editor = DungeonEditorOf(editors)) {
      SwitchToEditor(type, /*force_visible=*/true, /*from_dialog=*/true);
      // Mine and theirs share the Workbench canvas.
      editor->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);
      editor->SelectWorkspaceRoom(id);
    }
  });
}

absl::Status EditorManager::SaveBringInRestorePoint(const BringInPage& page) {
  // The project's own changed file is backed up by the save that joins it.
  if (!page.disk_sha256.empty())
    return absl::OkStatus();
  return rom_file_manager_.CreateRestorePoint(
      GetCurrentRom(),
      absl::StrFormat("%s %s", tr("Before bringing in"), page.source));
}

}  // namespace yaze::editor
