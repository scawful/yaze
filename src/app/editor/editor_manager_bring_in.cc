#include "app/editor/editor_manager_bring_in.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/editor_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

DungeonEditorV2* DungeonEditorOf(EditorSet* editors) {
  return editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                 : nullptr;
}

}  // namespace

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
    // The provider shares ownership, so the canvas can never outlive the rooms
    // it shows.
    editor->SetRoomReview(
        [rooms = page.rooms](int room_id) -> const DungeonRoomDocument* {
          const auto* room = rooms->Find(room_id);
          return room && room->theirs ? &*room->theirs : nullptr;
        },
        label);
    return absl::OkStatus();
  };
  if (const auto status = load(); !status.ok())
    page.unavailable = std::string(status.message());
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
    }
  }
}

void EditorManager::DrawBringInRooms(BringInPage& page, bool same_session) {
  if (!page.rooms) {
    ImGui::TextWrapped("%s", page.unavailable.c_str());
    return;
  }
  DungeonBringInView::Host host;
  host.editor = same_session ? DungeonEditorOf(GetCurrentEditorSet()) : nullptr;
  host.room_name = [this](int room_id) {
    return dungeon_project_labels::GetRoomLabel(&current_project_, room_id);
  };
  host.show_room = [this](int room_id) {
    // Switching editors rebuilds windows, so it waits for the end of the frame.
    QueueDeferredAction([this, room_id]() {
      auto* editor = DungeonEditorOf(GetCurrentEditorSet());
      if (!editor)
        return;
      SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true,
                     /*from_dialog=*/true);
      // Mine and theirs share the Workbench canvas.
      editor->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);
      editor->SelectWorkspaceRoom(room_id);
    });
  };
  page.rooms_view.Draw(*page.rooms, host);
}

}  // namespace yaze::editor
