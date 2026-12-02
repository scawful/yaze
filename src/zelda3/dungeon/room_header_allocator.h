#ifndef YAZE_ZELDA3_DUNGEON_ROOM_HEADER_ALLOCATOR_H
#define YAZE_ZELDA3_DUNGEON_ROOM_HEADER_ALLOCATOR_H

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"

namespace yaze::zelda3 {

inline constexpr uint32_t kRoomHeaderSize = 14;

// Gives a room whose header pointer is null (word < $8000) its first 14-byte
// header. The header lands in the first free run inside the caller's
// allocation ranges that:
//   - maps into the slot's header bank at $8000-$FFFF (the pointer is 16-bit),
//   - overlaps no header any other room resolves to,
//   - overlaps no header pointer slot of any room, and
//   - is erased (all $00 or all $FF), so unreferenced data is never reused.
struct RoomHeaderAllocationPlan {
  int room_id = 0;
  uint32_t slot_pc = 0;
  uint8_t bank = 0;
  uint16_t old_word = 0;
  uint16_t new_word = 0;
  uint32_t header_pc = 0;
  uint32_t header_snes = 0;
  std::array<uint8_t, kRoomHeaderSize> header_bytes{};
  std::optional<int> template_room;
  int existing_header_count = 0;

  // Half-open PC ranges the apply step writes: header bytes, then the slot.
  std::vector<std::pair<uint32_t, uint32_t>> WriteRanges() const {
    return {{header_pc, header_pc + kRoomHeaderSize}, {slot_pc, slot_pc + 2}};
  }
};

// Plans without writing. template_room copies that room's resolved header
// bytes; otherwise the header is 14 zero bytes.
absl::StatusOr<RoomHeaderAllocationPlan> PlanRoomHeaderAllocation(
    std::span<const uint8_t> rom, int room_id, std::optional<int> template_room,
    const std::vector<DungeonStreamPcRange>& allocation_ranges);

// Compare-and-swap apply: re-checks that the slot still holds plan.old_word
// and the target run is still erased, then writes the header and the slot,
// and reads the room's header back through ResolveRoomHeaderPc.
absl::Status ApplyRoomHeaderAllocation(std::vector<uint8_t>& rom,
                                       const RoomHeaderAllocationPlan& plan);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_ROOM_HEADER_ALLOCATOR_H
