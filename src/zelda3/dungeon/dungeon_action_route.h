#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ACTION_ROUTE_H
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ACTION_ROUTE_H

#include <set>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {

// HP uses eighths of a heart. Magic uses native meter units.
struct DungeonActionBudget {
  std::string from, to, mail = "green", magic_upgrade = "normal";
  int hp = 0, magic = 0;
  std::set<std::string> inventory, withheld;
};

// Evaluates only explicitly cited directed arcs in a hash-bound action graph.
// Returns one witness for each nondominated surviving (HP, magic) pair.
absl::StatusOr<nlohmann::json> FindDeclaredDungeonActionRoutes(
    std::string_view graph_bytes, std::string_view rom_sha256,
    const DungeonActionBudget& budget);

}  // namespace yaze::zelda3

#endif
