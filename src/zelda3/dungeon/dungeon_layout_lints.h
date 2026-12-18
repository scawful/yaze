#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_LAYOUT_LINTS_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_LAYOUT_LINTS_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace yaze {
class Rom;
namespace zelda3 {

class Room;

struct DungeonLayoutLintFinding {
  std::string id;
  std::string message;
  std::string location;
  std::string suggested_action;
  std::string finding_key;
  int room_id = 0;
  int tile_x = 0;  // 8px tile coord (0..63)
  int tile_y = 0;  // 8px tile coord (0..63)
  bool has_tile_target = false;
  std::optional<size_t> object_index;
  bool is_error = false;
};

// All 11 structural wall and layout lint rules shared by `z3ed dungeon-doctor`
// and the Yaze Dungeon Editor live room inspector / canvas overlay.
inline constexpr std::array<const char*, 11> kDungeonLayoutLintRuleIds = {
    "stacked_wall_face",
    "closed_wall_rim_no_ceiling_fill",
    "closed_wall_rim_incomplete_ceiling_fill",
    "wall_corner_missing_arm",
    "prop_overlaps_wall",
    "floor_overlaps_wall_or_stair",
    "wall_overwrites_stair",
    "swim_stair_water_polarity",
    "water_bleeds_outside_basin",
    "diagonal_wall_unmasked_back",
    "diagonal_wall_missing_join_wall",
};

std::vector<DungeonLayoutLintFinding> RunDungeonRoomLayoutLints(
    Rom* rom, const Room& room, int room_id);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_LAYOUT_LINTS_H_
