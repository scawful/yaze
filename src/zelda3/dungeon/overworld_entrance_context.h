#ifndef YAZE_ZELDA3_DUNGEON_OVERWORLD_ENTRANCE_CONTEXT_H_
#define YAZE_ZELDA3_DUNGEON_OVERWORLD_ENTRANCE_CONTEXT_H_
#include <map>
#include <set>
#include "absl/status/statusor.h"
namespace yaze {
class Rom;
namespace zelda3 {
// Only installed overworld placements and holes. Runtime-scripted warps and
// evidence of a player walking the path have separate provenance.
using EntrancePlacementMaps = std::map<int, std::set<int>>;
absl::StatusOr<EntrancePlacementMaps> ReadEntrancePlacementMaps(Rom& rom);
}  // namespace zelda3
}  // namespace yaze
#endif
