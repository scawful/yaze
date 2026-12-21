#ifndef YAZE_ZELDA3_DUNGEON_ROOM_ART_TRACE_H_
#define YAZE_ZELDA3_DUNGEON_ROOM_ART_TRACE_H_

#include <array>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace yaze::zelda3 {
// One render only. Ordered by object stream, including draws with no trace.
// Character references describe writes, not visibility after later passes.
struct RoomArtTrace {
  struct Placement {
    int id, x, y;
    // Draw order matters. Keep repeated writes and both tilemap layers.
    std::vector<uint32_t> cells;
    std::set<std::pair<int, int>> characters;
  };
  struct Slot {
    int sheet = -1;
    int world = -1;  // -1 global, -2 private override, otherwise window enum.
    std::array<uint8_t, 4096> pixels{};
    std::array<uint8_t, 4096> source{};
    uint64_t high = 0;
  };
  // Final upper/lower SNES tile words in row order (little endian).
  // FFFF means absent and FFFE means partial or unsupported coverage.
  std::vector<uint8_t> final_words;
  int merge = 0;
  std::vector<Placement> placements;
  // Slots 8 and 9 carry the two animation sources for $1B0 and $1C0.
  std::array<Slot, 10> slots;
  std::array<std::array<uint16_t, 16>, 8> colors{};
};
}  // namespace yaze::zelda3
#endif
