#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_TRACE_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_TILE8_TRACE_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze {
class Rom;
namespace zelda3 {
class Room;
}
namespace cli::handlers {

struct DungeonTile8Reference {
  int character;
  int object_id;
  std::string role;
  std::string source;
  int placement_index = -1;
  std::string name;
  int palette = -1;
};

struct DungeonTile8Trace {
  std::vector<DungeonTile8Reference> references;
  std::vector<std::string> unsupported;
};

// The caller supplies a room whose object and door streams have been loaded.
// Characters use the ten-bit BG index. One character can have several owners.
absl::StatusOr<DungeonTile8Trace> TraceDungeonTile8Room(
    Rom& rom, const zelda3::Room& room, bool oracle_project = false);
}  // namespace cli::handlers
}  // namespace yaze
#endif
