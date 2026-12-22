#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/status/statusor.h"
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

enum class RoomPartState : uint8_t {
  kSame,       // Theirs did not change it, or everybody agrees.
  kTheirs,     // Only theirs changed it: safe to bring in.
  kMine,       // Only mine changed it: stays as it is.
  kBroughtIn,  // Mine already equals their change.
  kConflict,   // Both changed it differently: needs an explicit choice.
};

enum class RoomPartChoice : uint8_t { kDefault, kMine, kTheirs };
using RoomPartChoices = std::array<RoomPartChoice, kDungeonRoomPartCount>;

struct DungeonRoomMergeStatus {
  std::array<RoomPartState, kDungeonRoomPartCount> parts{};

  RoomPartState at(DungeonRoomPart part) const {
    return parts[static_cast<size_t>(part)];
  }
  bool Any(RoomPartState state) const;
  // Theirs still has something this room does not.
  bool pending() const {
    return Any(RoomPartState::kTheirs) || Any(RoomPartState::kConflict);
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
    const DungeonRoomDocument& mine, const RoomPartChoices& choices = {});

// One short line for hover help, for example "44 -> 46 objects" or
// "palette 03 -> 05, tag 1 00 -> 1C".
std::string DescribeDungeonRoomPartChange(DungeonRoomPart part,
                                          const DungeonRoomDocument& from,
                                          const DungeonRoomDocument& to);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_MERGE_H_
