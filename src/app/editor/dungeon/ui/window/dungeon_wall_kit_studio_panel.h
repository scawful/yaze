#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/project.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze {
class Rom;
namespace editor {

class DungeonCanvasViewer;

// Unified Dungeon Wall-Kit Preview & Room Integrity Studio panel (Track Y1):
//   - Tab 1 (Wall-Kit & Styles): Live WKPM v1 / WSR1 inspection, read-only
//     Auto / Vanilla / Force Profile [1..N] canvas auditioning, and generic
//     project wall_profiles.json / styles.json discovery & room assignment.
//   - Tab 2 (Integrity & Stairs): 4-slot staircase destination + reciprocity
//     audit across all 296 rooms with 1-click return-room repair (Undo-backed),
//     incoming staircase browser, pit/holewarp safety audit, and custom
//     collision summary & overlay toggle.
class DungeonWallKitStudioPanel : public WindowContent {
 public:
  DungeonWallKitStudioPanel() = default;

  std::string GetId() const override { return "dungeon.wall_kit_studio"; }
  std::string GetDisplayName() const override {
    return "Wall-Kit & Room Studio";
  }
  std::string GetIcon() const override { return ICON_MD_AUTO_FIX_HIGH; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 46; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 390.0f; }

  void Draw(bool* p_open) override;

  void SetRom(Rom* rom) {
    if (rom_ != rom) {
      rom_ = rom;
      header_fallback_cache_.clear();
      audit_dirty_ = true;
    }
  }
  void SetProject(project::YazeProject* project) {
    if (project_ != project) {
      project_ = project;
      manifest_scanned_ = false;
    }
  }
  void SetRooms(DungeonRoomStore* rooms) {
    rooms_ = rooms;
    audit_dirty_ = true;
  }
  void SetCurrentRoomId(int room_id) {
    if (current_room_id_ != room_id) {
      current_room_id_ = room_id;
      audit_dirty_ = true;
      edit_status_.clear();
    }
  }
  void SetCanvasViewer(DungeonCanvasViewer* viewer) { canvas_viewer_ = viewer; }
  void SetMetadataEditCallback(
      std::function<absl::Status(int, const RoomMetadataEdit&)> callback) {
    on_metadata_edit_ = std::move(callback);
  }
  void SetJumpToRoomCallback(std::function<void(int)> callback) {
    on_jump_to_room_ = std::move(callback);
  }
  void InvalidateAuditCache() { audit_dirty_ = true; }

 private:
  void SyncProjectManifests();
  void LoadManifestPath(const std::filesystem::path& path);
  void RefreshRoomAudits();
  const zelda3::Room* LookupRoomForAudit(int room_id);
  void ApplyWallKitPreview(zelda3::Room& room,
                           zelda3::Room::WallKitPreviewMode mode,
                           uint8_t forced_profile_id);

  void DrawWallKitTab(zelda3::Room& room);
  void DrawIntegrityTab(zelda3::Room& room);

  Rom* rom_ = nullptr;
  project::YazeProject* project_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  DungeonCanvasViewer* canvas_viewer_ = nullptr;
  int current_room_id_ = -1;

  std::function<absl::Status(int, const RoomMetadataEdit&)> on_metadata_edit_;
  std::function<void(int)> on_jump_to_room_;

  // Generic discovered style/wall-profile JSON manifests.
  bool manifest_scanned_ = false;
  std::string bound_code_folder_;
  std::vector<std::filesystem::path> discovered_manifests_;
  int selected_manifest_index_ = -1;
  zelda3::DungeonStyleManifest manifest_;
  std::array<char, 512> manifest_path_buf_{};
  std::string manifest_status_;
  bool manifest_status_is_error_ = false;

  // Cached per-room integrity audits and lazy header fallback for unloaded rooms.
  bool audit_dirty_ = true;
  std::vector<std::unique_ptr<zelda3::Room>> header_fallback_cache_;
  zelda3::RoomStairAuditReport stair_audit_;
  zelda3::RoomPitAuditReport pit_audit_;
  int custom_collision_count_ = 0;

  std::string edit_status_;
  bool edit_status_is_error_ = false;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_WALL_KIT_STUDIO_PANEL_H_
