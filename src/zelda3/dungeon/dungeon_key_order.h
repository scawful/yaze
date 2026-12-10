#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_KEY_ORDER_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_KEY_ORDER_H_

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::zelda3 {

// A bidirectional seam between two regions. An empty lock id is a free
// crossing. One non-empty id identifies both faces of a single Small Key lock.
struct KeyOrderSeam {
  int a;
  int b;
  std::string lock;
};

struct DungeonKeyOrderResult {
  std::size_t states_examined = 0;
  bool exhausted = true;
  // The ordered lock IDs paid before the goal became reachable or before no
  // further spend could reach it. An empty sequence is a valid witness.
  std::optional<std::vector<std::string>> goal_order;
  std::optional<std::vector<std::string>> stranded_order;
};

// A monotone model: free travel is reversible, each region's available keys
// are collected once, and paid locks remain open in both directions. Inputs
// describe a design hypothesis. The result is scoped to that graph.
absl::StatusOr<DungeonKeyOrderResult> AnalyzeDungeonKeyOrders(
    const std::map<int, int>& region_keys,
    const std::vector<KeyOrderSeam>& seams, int start, int goal,
    int starting_keys, std::size_t state_limit = 8192);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_KEY_ORDER_H_
