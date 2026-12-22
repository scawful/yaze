#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/status/statusor.h"
#include "app/editor/core/bring_in_types.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"

namespace yaze::editor {

// The independently mergeable parts of one room. Objects carry their chest
// rewards; metadata is split so a stair retarget never drags a palette along.
enum class DungeonRoomPart : uint8_t {
  kObjects,
  kDoors,
  kSprites,
  kItems,
  kSettings,
  kDestinations,
  kCollision,
  kWater,
};
inline constexpr size_t kDungeonRoomPartCount = 8;

using DungeonRoomPartChoices =
    std::array<BringInPartChoice, kDungeonRoomPartCount>;

struct DungeonRoomMergeStatus {
  std::array<BringInPartState, kDungeonRoomPartCount> parts{};

  BringInPartState at(DungeonRoomPart part) const {
    return parts[static_cast<size_t>(part)];
  }
  bool Any(BringInPartState state) const;
  // Theirs still has something this room does not.
  bool pending() const {
    return Any(BringInPartState::kTheirs) || Any(BringInPartState::kConflict);
  }
  bool operator==(const DungeonRoomMergeStatus&) const = default;
};

struct DungeonRoomMergeResult {
  DungeonRoomDocument document;
  uint16_t domains = 0;  // kTransfer* bits taken from theirs; 0 is a no-op.
};

const char* DungeonRoomPartName(DungeonRoomPart part);
uint16_t DungeonRoomPartDomain(DungeonRoomPart part);
bool SameDungeonRoomPart(DungeonRoomPart part, const DungeonRoomDocument& a,
                         const DungeonRoomDocument& b);

// Compares decoded authored content, never ROM bytes or stream placement.
// Without a base nobody can say who made a difference, so every difference is
// a conflict.
DungeonRoomMergeStatus CompareDungeonRooms(const DungeonRoomDocument* base,
                                           const DungeonRoomDocument& theirs,
                                           const DungeonRoomDocument& mine);

// Starts from mine and takes the chosen parts of theirs. kDefault takes a part
// only theirs changed, and is refused for a conflict: nothing is picked
// silently.
absl::StatusOr<DungeonRoomMergeResult> MergeDungeonRoom(
    const DungeonRoomMergeStatus& status, const DungeonRoomDocument& theirs,
    const DungeonRoomDocument& mine,
    const DungeonRoomPartChoices& choices = {});

// One short line for hover help, for example "44 -> 46 objects" or
// "palette 03 -> 05, tag 1 00 -> 1C".
std::string DescribeDungeonRoomPartChange(DungeonRoomPart part,
                                          const DungeonRoomDocument& from,
                                          const DungeonRoomDocument& to);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_
