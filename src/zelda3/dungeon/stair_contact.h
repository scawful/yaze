#ifndef YAZE_ZELDA3_DUNGEON_STAIR_CONTACT_H_
#define YAZE_ZELDA3_DUNGEON_STAIR_CONTACT_H_

#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/object_drawer.h"

namespace yaze::zelda3 {

struct StairContactMember {
  int object_id, size, list, dx, dy;
  bool stair;
};
struct StairContactFamily {
  std::string name;
  std::string source_room;
  std::string digest;
  std::vector<StairContactMember> members;
};
absl::StatusOr<std::vector<StairContactFamily>> ReadStairContactLibrary(
    const std::filesystem::path& path);

// One room stream instance, before any clipping to an inspector window.
struct StairContactTrace {
  int index, object_id, size, list, x, y;
  std::vector<ObjectDrawer::TileTrace> writes;
};

// A finding qualifies the selected cell on one BG. The run ends, other cells,
// visible pixels and the gameplay landing need separate evidence.
struct StairContactFinding {
  std::string family, source_room, digest, verdict, reason;
  int stair_index = -1;
  int background = -1;  // 0 = BG1, 1 = BG2
  int expected_index = -1;
  int final_index =
      -1;  // -1 when a door, special table or unknown code wrote it
};
struct StairContactFinalOwner {
  bool known = false;
  int room_object_index = -1;
};
std::vector<StairContactFinding> InspectStairContactCell(
    const std::vector<StairContactFamily>& families,
    const std::vector<StairContactTrace>& instances, int x, int y,
    const std::array<StairContactFinalOwner, 2>& owners);
}  // namespace yaze::zelda3
#endif
