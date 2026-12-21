#include "app/editor/dungeon/inspectors/minecart_rubble_preview.h"

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

TEST(MinecartRubblePreviewTest, ExplainsRubbleRecoveryAcrossAllOracleRoutes) {
  zelda3::MinecartNetworkModel network;
  zelda3::MinecartRoomRouteView room99;
  room99.room_id = 0x99;
  zelda3::MinecartDockInfo dock10;
  dock10.route_id = 10;
  room99.docks.push_back(dock10);
  network.rooms[0x99] = room99;

  zelda3::MinecartRoomRouteView room79;
  room79.room_id = 0x79;
  network.rooms[0x79] = room79;

  zelda3::MinecartRideTraceResult ride;
  ride.outcome = zelda3::MinecartRideOutcome::kBlockedByRubble;
  zelda3::MinecartRoadblockInfo rubble;
  rubble.room_id = 0x99;
  rubble.is_registered_rubble = true;
  ride.blocking_rubble = rubble;
  ride.end_room_id = 0x99;

  // Existing Route 10 $099 wording stays intact.
  const char* r10_ok = GoronRubbleReturnHint(true, 10, network, ride);
  ASSERT_NE(r10_ok, nullptr);
  EXPECT_NE(std::string(r10_ok).find("Route 10 cart can return"),
            std::string::npos);

  // Route 14 at $099 has no matching Route 14 dock in room $099.
  const char* r14_missing = GoronRubbleReturnHint(true, 14, network, ride);
  ASSERT_NE(r14_missing, nullptr);
  EXPECT_NE(std::string(r14_missing).find("No matching cart placement"),
            std::string::npos);

  // Route 10 at $079 also warns when no matching dock exists.
  rubble.room_id = 0x79;
  ride.blocking_rubble = rubble;
  ride.end_room_id = 0x79;
  const char* r10_79_missing = GoronRubbleReturnHint(true, 10, network, ride);
  ASSERT_NE(r10_79_missing, nullptr);
  EXPECT_NE(std::string(r10_79_missing).find("No matching cart placement"),
            std::string::npos);

  // Adding a matching Route 10 dock in $079 switches to recovery guidance.
  network.rooms[0x79].docks.push_back(dock10);
  const char* r10_79_ok = GoronRubbleReturnHint(true, 10, network, ride);
  ASSERT_NE(r10_79_ok, nullptr);
  EXPECT_NE(std::string(r10_79_ok).find("matching cart placement exists"),
            std::string::npos);

  // Non-Oracle or non-rubble returns nullptr.
  EXPECT_EQ(GoronRubbleReturnHint(false, 10, network, ride), nullptr);
  ride.outcome = zelda3::MinecartRideOutcome::kReachedDock;
  EXPECT_EQ(GoronRubbleReturnHint(true, 10, network, ride), nullptr);
}

}  // namespace
}  // namespace yaze::editor
