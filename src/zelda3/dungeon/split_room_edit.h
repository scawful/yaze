#ifndef YAZE_ZELDA3_DUNGEON_SPLIT_ROOM_EDIT_H_
#define YAZE_ZELDA3_DUNGEON_SPLIT_ROOM_EDIT_H_

#include <cstdint>
#include <vector>
#include "absl/status/statusor.h"

namespace yaze {
class Rom;
}
namespace yaze::zelda3 {
struct SplitRoomObjectPlacement {
  int id, x, y, size;
};
struct SplitRoomPatch {
  struct Write {
    uint32_t pc;
    std::vector<uint8_t> before, after;
  };
  std::vector<Write> writes;
  uint32_t before_crc = 0, after_crc = 0;
  absl::Status Apply(Rom& rom, bool undo = false) const;
};
// Creation is qualified only for the final low-table placeholder in this
// descriptor revision. Other headerless slots can already have resource owners.
inline constexpr int kQualifiedSplitRoomCreationSlot = 0x13F;
absl::StatusOr<SplitRoomPatch> PlanSplitRoomCreation(const Rom& rom, int room);
// Cheap loader check for matrix drawing. Mutations additionally validate the
// session write policy and the complete layout at the time of the command.
bool HasStagedSplitRoomLoaders(const Rom& rom);
absl::Status CheckSplitRoomAuthoringRom(const Rom& rom);
absl::StatusOr<SplitRoomPatch> PlanSplitRoomObjectPlacement(
    const Rom& rom, int room, SplitRoomObjectPlacement object);
}  // namespace yaze::zelda3
#endif
