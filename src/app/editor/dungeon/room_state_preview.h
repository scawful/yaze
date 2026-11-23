#ifndef YAZE_APP_EDITOR_DUNGEON_ROOM_STATE_PREVIEW_H_
#define YAZE_APP_EDITOR_DUNGEON_ROOM_STATE_PREVIEW_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "zelda3/dungeon/room_state_manifest.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}
namespace zelda3 {
class Room;
struct GameData;
}  // namespace zelda3
namespace editor {

// "WaterGateStates & $04 set" for each condition, joined with " and "; "always"
// for a state with no condition.
std::string DescribeRoomStateConditions(
    const zelda3::RoomStateDefinition& state);

// "native" or the file path, for display.
std::string DescribeRoomStateSource(const zelda3::RoomStateSource& source);

// What a room's collision says about water, for one rendered room.
struct RoomWaterView {
  zelda3::RoomStateCollision collision;
  zelda3::RoomWaterClassMap classes;
};

// Read-only preview of a room's named states (for example drained and
// flooded) from the project's room-state manifest.
//
// The preview is always a second, detached Room built from the state's own
// object stream. The room the editor saves from is never read into, written
// to, or marked dirty, and the ROM is only read. No ImGui here; the canvas
// viewer draws the switcher and the overlay.
class RoomStatePreview {
 public:
  // Manifest location inside the project's code folder.
  static constexpr const char* kManifestRelativePath =
      "Dungeons/room_states.json";

  RoomStatePreview();
  ~RoomStatePreview();
  RoomStatePreview(const RoomStatePreview&) = delete;
  RoomStatePreview& operator=(const RoomStatePreview&) = delete;

  // Forgets the manifest, the selection and the built preview room.
  void Reset();
  // Drops the built preview room and the cached water view. The manifest and
  // the selection stay, so the same state is rebuilt on the next frame.
  void InvalidateRender();

  // Call once per frame. Loads the manifest from the project's code folder
  // when the ROM, game data or project changes, and reloads it when the file
  // changes on disk. A project without the file simply has no states.
  void Sync(Rom* rom, zelda3::GameData* game_data,
            const project::YazeProject* project);

  // Binds a manifest directly, with `root` as the folder its files are
  // relative to. Sync() leaves a directly bound manifest alone.
  void SetManifest(Rom* rom, zelda3::GameData* game_data,
                   zelda3::RoomStateManifest manifest,
                   std::filesystem::path root);

  bool has_manifest() const { return manifest_.has_value(); }
  // Why the manifest file could not be used; empty when it loaded or is absent.
  const std::string& manifest_error() const { return manifest_error_; }
  const std::filesystem::path& manifest_path() const { return manifest_path_; }

  // The room's states, or null when the manifest does not list the room.
  const zelda3::RoomStateSet* StatesFor(int room_id) const;

  // Selects a state to preview. An empty name returns to the saved room. A
  // state that cannot be read or decoded leaves the saved room showing and
  // returns the error, which names the room and the state.
  absl::Status Select(int room_id, std::string_view state_name);

  // True while `room_id` shows a state other than the saved room.
  bool previewing(int room_id) const {
    return resolved_.has_value() && selected_room_id_ == room_id;
  }
  // The previewed state's name, or empty when `room_id` shows the saved room.
  std::string_view selected_state(int room_id) const;
  const zelda3::ResolvedRoomState* resolved(int room_id) const {
    return previewing(room_id) ? &*resolved_ : nullptr;
  }
  // True when the previewed state's objects are byte-identical to the saved
  // room's, so the saved room already is that state.
  bool objects_match_saved() const { return objects_match_saved_; }
  // The last Select() failure for `room_id`; empty otherwise.
  std::string_view select_error(int room_id) const;

  // The detached room for the previewed state, rendered with
  // `entrance_blockset`. Null when `room_id` is not previewing. The pointer
  // stays valid until the next rebuild; compare preview_generation().
  zelda3::Room* PreviewRoom(int room_id, uint8_t entrance_blockset);
  // Changes every time the preview room is rebuilt or dropped.
  uint64_t preview_generation() const { return preview_generation_; }

  // Collision and water classes for `room`. Pass the preview room with
  // `state_preview` true to apply the state's collision list, or the saved
  // room with false for its own collision. Cached until the room changes.
  const RoomWaterView* WaterView(const zelda3::Room& room, bool state_preview);

 private:
  void LoadManifestFile();
  void DropPreviewRoom();
  void ClearSelection();

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  const project::YazeProject* project_ = nullptr;
  std::string project_code_folder_;
  bool bound_directly_ = false;

  std::filesystem::path root_;
  std::filesystem::path manifest_path_;
  std::optional<zelda3::RoomStateManifest> manifest_;
  std::string manifest_error_;
  std::optional<std::filesystem::file_time_type> manifest_write_time_;
  std::chrono::steady_clock::time_point next_manifest_check_{};

  int selected_room_id_ = -1;
  std::optional<zelda3::ResolvedRoomState> resolved_;
  bool objects_match_saved_ = false;
  int error_room_id_ = -1;
  std::string select_error_;

  std::unique_ptr<zelda3::Room> preview_room_;
  uint8_t preview_entrance_blockset_ = 0xFF;
  uint64_t preview_generation_ = 0;

  std::unique_ptr<RoomWaterView> water_view_;
  const zelda3::Room* water_room_ = nullptr;
  uint64_t water_room_revision_ = 0;
  uint64_t water_collision_hash_ = 0;
  uint64_t water_generation_ = 0;
  bool water_state_preview_ = false;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_ROOM_STATE_PREVIEW_H_
