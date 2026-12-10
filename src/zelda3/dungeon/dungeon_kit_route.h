#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_KIT_ROUTE_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_KIT_ROUTE_H_

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_path_audit.h"

namespace yaze::zelda3 {

inline constexpr int kMaxKitRouteRooms = 16;

// Use an exact ID from the path audit, or a 2x2 Link-footprint anchor in
// Tile8 coordinates. Starting a query at a portal never puts Link in a cart.
struct KitRouteEndpoint {
  std::string portal;
  int room = -1;
  int x = -1;
  int y = -1;
  int layer = 0;
};

struct DungeonKitRouteQuery {
  KitRouteEndpoint from;
  KitRouteEndpoint to;
  // Foot is implicit. Only "feather" and "cart" add traversal edges.
  std::set<std::string> inventory;
  std::set<std::string> withheld;
};

enum class KitRouteStatus { kPotentialRoute, kAbsentInModel, kUnknown };

struct DungeonKitRouteResult {
  KitRouteStatus status = KitRouteStatus::kUnknown;
  std::string reason;
  std::set<std::string> unmodeled_inventory;
  std::vector<int> missing_collision_rooms;
  int states_reached = 0;
  std::vector<PathWitnessStep> witness;
};

absl::StatusOr<DungeonKitRouteResult> FindDungeonKitRoute(
    const std::vector<DungeonPathRoomInput>& rooms,
    const DungeonKitRouteQuery& query,
    const DungeonPathAuditOptions& options = {});
absl::StatusOr<DungeonKitRouteResult> FindDungeonKitRouteFromRom(
    Rom& rom, const std::vector<int>& room_ids,
    const DungeonKitRouteQuery& query,
    const DungeonPathAuditOptions& options = {});

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_KIT_ROUTE_H_
