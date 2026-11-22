#ifndef YAZE_SRC_CLI_HANDLERS_GAME_ENTITY_DIFF_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_ENTITY_DIFF_H_

#include <algorithm>
#include <cstddef>
#include <map>
#include <type_traits>
#include <utility>
#include <vector>

namespace yaze::cli::handlers {

// Shared matching passes for dungeon-room-diff and overworld-map-diff.
//
// Both commands compare two ordered entity lists (objects, sprites, doors,
// entrances...). The passes below pair entries and leave the rest in the
// "left" index lists. A caller runs them from strictest to loosest; whatever
// stays unmatched after the last pass is reported as removed (before list) or
// added (after list).

// One matched entry: an index into the before list and one into the after
// list.
struct EntityPair {
  size_t before = 0;
  size_t after = 0;
};

// Pairs equal entries in list order: each unmatched before entry takes the
// first unmatched after entry that `same` accepts. Matched indices leave
// `before_left` and `after_left`.
template <typename T, typename Same>
std::vector<EntityPair> TakeExactPairs(const std::vector<T>& before,
                                       const std::vector<T>& after,
                                       std::vector<size_t>* before_left,
                                       std::vector<size_t>* after_left,
                                       Same same) {
  std::vector<EntityPair> pairs;
  std::vector<size_t> before_rest;
  std::vector<bool> taken(after_left->size(), false);
  for (size_t before_index : *before_left) {
    bool matched = false;
    for (size_t slot = 0; slot < after_left->size(); ++slot) {
      if (taken[slot]) {
        continue;
      }
      const size_t after_index = (*after_left)[slot];
      if (same(before[before_index], after[after_index])) {
        taken[slot] = true;
        pairs.push_back({before_index, after_index});
        matched = true;
        break;
      }
    }
    if (!matched) {
      before_rest.push_back(before_index);
    }
  }
  std::vector<size_t> after_rest;
  for (size_t slot = 0; slot < after_left->size(); ++slot) {
    if (!taken[slot]) {
      after_rest.push_back((*after_left)[slot]);
    }
  }
  *before_left = std::move(before_rest);
  *after_left = std::move(after_rest);
  return pairs;
}

// Pairs entries that share a key only when the key has exactly one unmatched
// entry on each side. A key with two or more candidates on either side is
// ambiguous: its entries stay unmatched, so the caller reports them as
// removed and added instead of guessing which one moved.
template <typename T, typename KeyFn>
std::vector<EntityPair> TakeUniqueKeyPairs(const std::vector<T>& before,
                                           const std::vector<T>& after,
                                           std::vector<size_t>* before_left,
                                           std::vector<size_t>* after_left,
                                           KeyFn key_of) {
  using Key = std::decay_t<std::invoke_result_t<KeyFn, const T&>>;
  struct Group {
    std::vector<size_t> before;
    std::vector<size_t> after;
  };
  std::map<Key, Group> groups;
  for (size_t index : *before_left) {
    groups[key_of(before[index])].before.push_back(index);
  }
  for (size_t index : *after_left) {
    groups[key_of(after[index])].after.push_back(index);
  }

  std::vector<EntityPair> pairs;
  for (const auto& [key, group] : groups) {
    if (group.before.size() == 1 && group.after.size() == 1) {
      pairs.push_back({group.before.front(), group.after.front()});
    }
  }
  std::sort(pairs.begin(), pairs.end(),
            [](const EntityPair& lhs, const EntityPair& rhs) {
              return lhs.before < rhs.before;
            });

  const auto drop = [](std::vector<size_t>* left,
                       const std::vector<size_t>& matched) {
    left->erase(std::remove_if(left->begin(), left->end(),
                               [&matched](size_t index) {
                                 return std::find(matched.begin(),
                                                  matched.end(),
                                                  index) != matched.end();
                               }),
                left->end());
  };
  std::vector<size_t> matched_before;
  std::vector<size_t> matched_after;
  for (const EntityPair& pair : pairs) {
    matched_before.push_back(pair.before);
    matched_after.push_back(pair.after);
  }
  drop(before_left, matched_before);
  drop(after_left, matched_after);
  return pairs;
}

// All indices 0..count-1, the starting "left" list for a pass sequence.
inline std::vector<size_t> AllEntityIndices(size_t count) {
  std::vector<size_t> indices(count);
  for (size_t index = 0; index < count; ++index) {
    indices[index] = index;
  }
  return indices;
}

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_ENTITY_DIFF_H_
