#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_room_merge.h"
#include "rom/rom.h"

namespace yaze::editor {

class DungeonEditorV2;

// One room the other copy changed.
struct BringInRoom {
  int room_id = -1;
  std::optional<DungeonRoomDocument> base;
  std::optional<DungeonRoomDocument> theirs;
  std::optional<DungeonRoomDocument> mine;
  DungeonRoomMergeStatus status;
  DungeonRoomPartChoices choices{};
  // Parts this project cannot save for this room yet. Never brought in.
  std::array<bool, kDungeonRoomPartCount> blocked{};
  std::string reason;

  bool pending(DungeonRoomPart part) const;
  BringInState state() const;
};

// One room of the open project to put back on top of the other copy.
struct RoomToKeep {
  int room_id = -1;
  DungeonRoomDocument document;
  uint16_t domains = 0;
};

// Every room with unsaved changes, whole. Reads only.
absl::StatusOr<std::vector<RoomToKeep>> CaptureUnsavedRooms(
    DungeonEditorV2& mine);

// Rooms another copy of the project changed since the common base, compared
// with the open editor by decoded content. It owns copies of the other
// documents, so the source files can change or go away. The open editor is
// passed in for each call and only BringIn/BringInAll edit it.
class DungeonBringIn {
 public:
  // `base` is the version both copies started from. Without it every
  // difference is a conflict. `mine` is read, never changed.
  static absl::StatusOr<std::unique_ptr<DungeonBringIn>> Load(
      const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
      DungeonEditorV2& mine);
  // One room of an older copy, set to take all of it. It is listed even when
  // it matches the open room.
  static absl::StatusOr<std::unique_ptr<DungeonBringIn>> LoadVersion(
      const std::vector<uint8_t>& copy, int room_id, DungeonEditorV2& mine);
  // Whether two LoadVersion results hold the same room content.
  static bool SameVersion(const DungeonBringIn& a, const DungeonBringIn& b);

  const std::vector<BringInRoom>& rooms() const { return rooms_; }
  const BringInRoom* Find(int room_id) const;
  int Count(BringInState state) const;
  bool has_base() const { return has_base_; }

  // Re-reads the open rooms, so an edit or Undo there shows up here.
  void Refresh(DungeonEditorV2& mine);
  void Choose(int room_id, DungeonRoomPart part, BringInPartChoice choice);
  void ChooseAll(int room_id, BringInPartChoice choice);

  // One Undo step. Refused without changing anything on an undecided conflict
  // or when the result cannot be saved, for example when it does not fit.
  absl::Status BringIn(DungeonEditorV2& mine, int room_id);
  // Every ready room, one Undo step each. Conflicts are left alone.
  BringInAllResult BringInAll(DungeonEditorV2& mine);

  // The rooms that must be put back once the open project continues from
  // `theirs`, the bytes this list was loaded from. Rooms nobody turned down
  // take their version. Refused on an undecided conflict or when the result
  // would not save; edits nothing.
  absl::StatusOr<std::vector<RoomToKeep>> PlanMoveOnto(
      const std::vector<uint8_t>& theirs, DungeonEditorV2& mine);

 private:
  static absl::StatusOr<std::unique_ptr<DungeonBringIn>> Load(
      const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
      DungeonEditorV2& mine, std::optional<int> only);
  void RefreshRoom(DungeonEditorV2& mine, BringInRoom& room);
  BringInRoom* FindMutable(int room_id);

  std::vector<BringInRoom> rooms_;
  bool has_base_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_H_
