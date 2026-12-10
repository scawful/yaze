#include "zelda3/dungeon/dungeon_key_order.h"

#include <algorithm>
#include <cstdint>
#include <queue>
#include <set>

#include "absl/status/status.h"

namespace yaze::zelda3 {

absl::StatusOr<DungeonKeyOrderResult> AnalyzeDungeonKeyOrders(
    const std::map<int, int>& region_keys,
    const std::vector<KeyOrderSeam>& seams, int start, int goal,
    int starting_keys, std::size_t state_limit) {
  if (!region_keys.count(start) || !region_keys.count(goal) ||
      starting_keys < 0 || state_limit == 0)
    return absl::InvalidArgumentError(
        "Invalid key-order endpoints, starting keys or search limit");
  for (const auto& [region, count] : region_keys)
    if (count < 0)
      return absl::InvalidArgumentError("Negative key source count");

  // Number the locks without imposing a bit-width limit on large dungeons.
  struct Edge {
    int destination;
    int lock;
  };
  std::map<int, std::vector<Edge>> neighbors;
  std::vector<std::string> locks;
  std::set<std::string> seen_locks;
  for (const auto& seam : seams) {
    if (!region_keys.count(seam.a) || !region_keys.count(seam.b))
      return absl::InvalidArgumentError("Unknown key-order seam endpoint");
    int index = -1;
    if (!seam.lock.empty()) {
      if (!seen_locks.insert(seam.lock).second)
        return absl::InvalidArgumentError("Duplicate key-order lock id");
      index = static_cast<int>(locks.size());
      locks.push_back(seam.lock);
    }
    neighbors[seam.a].push_back({seam.b, index});
    neighbors[seam.b].push_back({seam.a, index});
  }

  struct State {
    std::vector<int> opened;  // sorted for state equivalence
    std::size_t parent;
    int paid;
  };
  std::vector<State> states = {{{}, 0, -1}};
  std::set<std::vector<int>> discovered = {{}};
  auto witness = [&](std::size_t i) {
    std::vector<std::string> order;
    while (states[i].paid >= 0) {
      order.push_back(locks[states[i].paid]);
      i = states[i].parent;
    }
    std::reverse(order.begin(), order.end());
    return order;
  };

  DungeonKeyOrderResult result;
  for (std::size_t i = 0; i < states.size(); ++i) {
    ++result.states_examined;
    const auto opened = states[i].opened;
    // Recompute the accessible component. Every opened edge stays open, so
    // collected keys are exactly the sources in this component. Summing once
    // per region and subtracting once per lock prevents farming on revisits.
    std::set<int> reachable = {start};
    std::set<int> payable;
    std::queue<int> pending;
    pending.push(start);
    int64_t keys = static_cast<int64_t>(starting_keys) -
                   static_cast<int64_t>(opened.size());
    while (!pending.empty()) {
      int here = pending.front();
      pending.pop();
      keys += region_keys.at(here);
      for (const auto& edge : neighbors[here]) {
        if (edge.lock >= 0 &&
            !std::binary_search(opened.begin(), opened.end(), edge.lock)) {
          payable.insert(edge.lock);
        } else if (reachable.insert(edge.destination).second) {
          pending.push(edge.destination);
        }
      }
    }
    if (reachable.count(goal)) {
      if (!result.goal_order)
        result.goal_order = witness(i);
      continue;
    }
    if (keys == 0 || payable.empty()) {
      if (!result.stranded_order)
        result.stranded_order = witness(i);
      continue;
    }
    for (int lock : payable) {
      auto next = opened;
      next.insert(std::lower_bound(next.begin(), next.end(), lock), lock);
      if (discovered.count(next))
        continue;
      if (states.size() == state_limit) {
        result.exhausted = false;
        continue;
      }
      discovered.insert(next);
      states.push_back({std::move(next), i, lock});
    }
  }
  return result;
}

}  // namespace yaze::zelda3
