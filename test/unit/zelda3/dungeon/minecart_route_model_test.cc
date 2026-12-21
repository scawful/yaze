#include "zelda3/dungeon/minecart_route_model.h"
#include "zelda3/dungeon/minecart_junction.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rom/rom.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(MinecartRouteModelTest, OccupiedStopsAndRailCellsRespectFloor) {
  for (const int cart_x : {20, 24}) {
    for (const int floor : {0, 1}) {
      MinecartNetworkModel model;
      auto& view = model.rooms[0x89];
      view.room_id = 0x89;
      auto& grid = floor ? view.rail_tiles_floor1 : view.rail_tiles_floor0;
      grid[34 * 64 + 18] = 0xB9;
      grid[34 * 64 + 20] = 0xB0;
      grid[34 * 64 + 22] = 0xB0;
      grid[34 * 64 + 24] = 0xBA;
      MinecartDockInfo parked;
      parked.room_id = view.room_id;
      parked.tile_x = cart_x;
      parked.tile_y = 34;
      parked.route_id = 14;
      parked.layer = 1 - floor;
      view.docks.push_back(parked);

      MinecartRideTraceOptions opts;
      opts.start_room_id = view.room_id;
      opts.start_tile_x = 18;
      opts.start_tile_y = 34;
      opts.start_floor = floor;
      opts.route_id = 10;
      const auto clear = TraceMinecartRide(model, opts);
      EXPECT_EQ(clear.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(clear.end_tile_x, 24);
      EXPECT_TRUE(clear.issues.empty());

      view.docks.front().layer = floor;
      const auto blocked = TraceMinecartRide(model, opts);
      EXPECT_EQ(blocked.outcome, MinecartRideOutcome::kBlockedByCart);
      EXPECT_EQ(blocked.end_tile_x, cart_x);
      ASSERT_EQ(blocked.issues.size(), 1u);
      EXPECT_EQ(blocked.issues.front().code, cart_x == 24
                                                 ? "occupied_dock_collision"
                                                 : "competing_cart_on_track");
    }
  }
}

TEST(MinecartRouteModelTest, CompetingRoutesExcludeStackedCartOnOtherFloor) {
  MinecartRoomInput room;
  room.room_id = 0x89;
  room.custom_collision.SetOverride(34 * 64 + 18, 0xB9);
  room.custom_collision.SetOverride(34 * 64 + 20, 0xBA);
  room.sprites.emplace_back(kMinecartSpriteId, 9, 17, 10, 0);
  room.sprites.emplace_back(kMinecartSpriteId, 10, 17, 14, 0);
  room.sprites.emplace_back(kMinecartSpriteId, 10, 17, 15, 1);
  const auto model = BuildMinecartNetworkModel({room});
  const auto* route = model.FindRoute(10);
  ASSERT_NE(route, nullptr);
  EXPECT_THAT(route->competing_route_ids, ElementsAre(14));
}

TEST(MinecartRouteModelTest, ParsesAsmStartTableAndLocalCoords) {
  std::string asm_text;
  asm_text += ".TrackStartingRooms\n";
  for (int i = 0; i < 8; ++i) {
    asm_text += "  dw $0098, $0000, $0089, $0000\n";
  }
  asm_text += ".TrackStartingRoomsEnd\n";
  asm_text += ".TrackStartingX\n";
  for (int i = 0; i < 8; ++i) {
    asm_text += "  dw $1160, $0000, $1270, $0000\n";
  }
  asm_text += ".TrackStartingXEnd\n";
  asm_text += ".TrackStartingY\n";
  for (int i = 0; i < 8; ++i) {
    asm_text += "  dw $1380, $0000, $1110, $0000\n";
  }
  asm_text += ".TrackStartingYEnd\n";

  auto parsed = ParseMinecartStartTableFromAsm(asm_text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->size(), 32u);

  EXPECT_EQ((*parsed)[0].room_id, 0x0098);
  EXPECT_EQ((*parsed)[0].start_x, 0x1160);
  EXPECT_EQ((*parsed)[0].start_y, 0x1380);
  auto c0 = MinecartStartLocalTileCoords((*parsed)[0]);
  ASSERT_TRUE(c0.has_value());
  EXPECT_EQ(c0->first, 44);
  EXPECT_EQ(c0->second, 48);

  EXPECT_EQ((*parsed)[2].room_id, 0x0089);
  auto c2 = MinecartStartLocalTileCoords((*parsed)[2]);
  ASSERT_TRUE(c2.has_value());
  EXPECT_EQ(c2->first, 14);
  EXPECT_EQ(c2->second, 34);

  EXPECT_FALSE(MinecartStartLocalTileCoords((*parsed)[1]).has_value());
}

TEST(MinecartRouteModelTest, SwitchAndCornerExitTablesMatchAsmContract) {
  EXPECT_EQ(ResolveMinecartCornerExitDir(0xB2, kMinecartDirNorth),
            kMinecartDirEast);
  EXPECT_EQ(ResolveMinecartCornerExitDir(0xB2, kMinecartDirWest),
            kMinecartDirSouth);
  EXPECT_EQ(ResolveMinecartCornerExitDir(0xB2, kMinecartDirEast),
            kMinecartDirNone);

  EXPECT_EQ(ResolveMinecartCornerExitDir(0xB5, kMinecartDirSouth),
            kMinecartDirWest);
  EXPECT_EQ(ResolveMinecartCornerExitDir(0xB5, kMinecartDirEast),
            kMinecartDirNorth);

  // $D3 BR <-> BL switch at (48,48) entered moving West:
  // Off = BR -> continues straight West; On = BL -> turns North.
  EXPECT_EQ(ResolveMinecartSwitchExitDir(0xD3, kMinecartDirWest, false),
            kMinecartDirWest);
  EXPECT_EQ(ResolveMinecartSwitchExitDir(0xD3, kMinecartDirWest, true),
            kMinecartDirNorth);

  // $D0 TL <-> TR entered moving North turns East (Off) or West (On).
  EXPECT_EQ(ResolveMinecartSwitchExitDir(0xD0, kMinecartDirNorth, false),
            kMinecartDirEast);
  EXPECT_EQ(ResolveMinecartSwitchExitDir(0xD0, kMinecartDirNorth, true),
            kMinecartDirWest);

  const auto ports_d3 = MinecartSwitchTileStatePorts(0xD3);
  EXPECT_EQ(ports_d3.first, kMinecartDirNorth | kMinecartDirWest);
  EXPECT_EQ(ports_d3.second, kMinecartDirNorth | kMinecartDirEast);
}

TEST(MinecartRouteModelTest,
     TwoWheelRubbleProbeStopsAllDirectionsAndBothFloors) {
  // Verify N, S, E, W two-wheel probes on both floor 0 and floor 1, and
  // verify clearing a roadblock lets the cart advance to the next one / dock.
  struct DirCase {
    uint8_t stop_tile;
    uint8_t dir;
    int start_x;
    int start_y;
    int rubble_x;
    int rubble_y;
    int end_x;
    int end_y;
    bool straight_horizontal;
  };
  const std::vector<DirCase> cases = {
      {0xB7, kMinecartDirSouth, 14, 10, 13, 16, 14, 22, false},  // S leading W
      {0xB8, kMinecartDirNorth, 14, 22, 15, 14, 14, 10,
       false},                                                 // N second wheel
      {0xB9, kMinecartDirEast, 10, 14, 16, 15, 22, 14, true},  // E second wheel
      {0xBA, kMinecartDirWest, 22, 14, 14, 13, 10, 14, true},  // W leading
  };

  for (int floor : {0, 1}) {
    for (const auto& dc : cases) {
      MinecartRoomInput input;
      input.room_id = 0x50;
      const uint8_t layer = floor == 1 ? 1 : 0;
      if (dc.straight_horizontal) {
        input.objects.emplace_back(0x59, 10, 14, 6, layer);
      } else {
        input.objects.emplace_back(0x5A, 14, 10, 6, layer);
      }
      // Put loose rubble offset by 1 Tile8 so it tests asymmetric wheel probing.
      input.objects.emplace_back(kMinecartLooseRubbleObjectId, dc.rubble_x,
                                 dc.rubble_y, kMinecartLooseRubbleSubtype,
                                 layer);

      if (floor == 0) {
        input.custom_collision.SetOverride(dc.start_y * 64 + dc.start_x,
                                           dc.stop_tile);
        input.custom_collision.SetOverride(
            dc.end_y * 64 + dc.end_x, MinecartStopTileForBumperDir(dc.dir));
      } else {
        // Test visual layer 1 rails plus custom start tile overrides cleanly.
        input.custom_collision.SetOverride(dc.start_y * 64 + dc.start_x,
                                           dc.stop_tile);
        input.custom_collision.SetOverride(
            dc.end_y * 64 + dc.end_x, MinecartStopTileForBumperDir(dc.dir));
      }
      // Override Floor 1 rail_tiles explicitly in model below if floor == 1
      MinecartNetworkModel model = BuildMinecartNetworkModel({input});
      if (floor == 1) {
        auto& view = model.rooms.at(0x50);
        view.rail_tiles_floor1[dc.start_y * 64 + dc.start_x] = dc.stop_tile;
        view.rail_tiles_floor1[dc.end_y * 64 + dc.end_x] =
            MinecartStopTileForBumperDir(dc.dir);
      }

      MinecartRideTraceOptions opts;
      opts.start_room_id = 0x50;
      opts.start_tile_x = dc.start_x;
      opts.start_tile_y = dc.start_y;
      opts.start_dir = dc.dir;
      opts.start_floor = floor;

      auto blocked = TraceMinecartRide(model, opts);
      EXPECT_EQ(blocked.outcome, MinecartRideOutcome::kBlockedByRubble);
      ASSERT_TRUE(blocked.blocking_rubble.has_value());
      EXPECT_EQ(blocked.blocking_rubble->tile_x, dc.rubble_x);
      EXPECT_EQ(blocked.blocking_rubble->tile_y, dc.rubble_y);

      opts.rubble_states[{0x50, 1}] = RubbleSimState::kCleared;
      auto cleared = TraceMinecartRide(model, opts);
      EXPECT_EQ(cleared.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(cleared.end_tile_x, dc.end_x);
      EXPECT_EQ(cleared.end_tile_y, dc.end_y);
    }
  }
}

TEST(MinecartRouteModelTest,
     DetectsSlotOverflowMissingRestorationAndCrossRoomTrace) {
  MinecartRoomInput room_north;
  room_north.room_id = 0x89;
  room_north.objects.emplace_back(0x5A, 14, 34, 14, 0);
  room_north.custom_collision.SetOverride(34 * 64 + 14, 0xB8);  // Departs N
  room_north.sprites.emplace_back(kMinecartSpriteId, 7, 17, 10, 0);

  // Room with horizontal track going south edge -> north edge into 0x99
  MinecartRoomInput room_a;
  room_a.room_id = 0x89;
  room_a.objects.emplace_back(0x5A, 46, 34, 14, 0);
  room_a.custom_collision.SetOverride(34 * 64 + 46, 0xB7);  // Departs S
  room_a.custom_collision.SetOverride(62 * 64 + 46, 0xB1);
  room_a.sprites.emplace_back(kMinecartSpriteId, 23, 17, 10, 0);

  MinecartRoomInput room_b;
  room_b.room_id = 0x99;
  room_b.objects.emplace_back(0x5A, 46, 0, 4, 0);
  room_b.custom_collision.SetOverride(8 * 64 + 46, 0xB8);  // StopSouth
  // 16 pots + 1 loose rubble => overflow!
  for (int i = 0; i < 16; ++i) {
    room_b.objects.emplace_back(0xFAF, (i * 2) % 32, 20, 0, 0);
  }
  room_b.objects.emplace_back(kMinecartLooseRubbleObjectId, 46, 4,
                              kMinecartLooseRubbleSubtype, 0);

  std::vector<MinecartTrackStart> starts = {
      MinecartTrackStart{10, 0x89, (0x89 & 15) * 512 + 46 * 8,
                         (0x89 >> 4) * 512 + 34 * 8},
  };
  auto network = BuildMinecartNetworkModel({room_a, room_b}, starts);

  const auto* route = network.FindRoute(10);
  ASSERT_NE(route, nullptr);
  EXPECT_TRUE(route->missing_restoration_rooms.empty());
  EXPECT_TRUE(route->missing_restoration_rubble.empty());
  EXPECT_TRUE(std::any_of(network.network_findings.begin(),
                          network.network_findings.end(),
                          [](const auto& issue) {
                            return issue.room_id == 0x99 &&
                                   issue.code == "interactive_slot_overflow";
                          }));

  const auto* view_b = network.FindRoom(0x99);
  ASSERT_NE(view_b, nullptr);
  EXPECT_EQ(view_b->interactive_slot_count, 17);
  ASSERT_EQ(view_b->roadblocks.size(), 1u);
  EXPECT_FALSE(view_b->roadblocks[0].is_registered_rubble);

  MinecartRideTraceOptions opts;
  opts.start_room_id = 0x89;
  opts.start_tile_x = 46;
  opts.start_tile_y = 34;
  opts.start_dir = kMinecartDirSouth;
  opts.route_id = 10;
  const auto overflow = TraceMinecartRide(network, opts);
  EXPECT_FALSE(overflow.blocking_rubble.has_value());
  EXPECT_EQ(overflow.outcome, MinecartRideOutcome::kReachedDock);

  // Free two slots for the on-track and beside-track controls below.
  room_b.objects.erase(room_b.objects.begin() + 1, room_b.objects.begin() + 3);
  auto registered = BuildMinecartNetworkModel({room_a, room_b}, starts);
  auto blocked = TraceMinecartRide(registered, opts);
  EXPECT_EQ(blocked.outcome, MinecartRideOutcome::kBlockedByRubble);
  EXPECT_EQ(blocked.end_room_id, 0x99);

  // Same route and room, but the rubble is beside the track.
  room_b.objects.pop_back();
  room_b.objects.emplace_back(kMinecartLooseRubbleObjectId, 54, 4,
                              kMinecartLooseRubbleSubtype, 0);
  auto clear = BuildMinecartNetworkModel({room_a, room_b}, starts);
  ASSERT_NE(clear.FindRoute(10), nullptr);
  EXPECT_TRUE(clear.FindRoute(10)->missing_restoration_rooms.empty());
  EXPECT_EQ(TraceMinecartRide(clear, opts).outcome,
            MinecartRideOutcome::kReachedDock);

  // Report the contacted object even when another one is listed first.
  room_b.objects.emplace_back(kMinecartLooseRubbleObjectId, 46, 4,
                              kMinecartLooseRubbleSubtype, 0);
  auto mixed = BuildMinecartNetworkModel({room_a, room_b}, starts);
  ASSERT_NE(mixed.FindRoute(10), nullptr);
  EXPECT_THAT(mixed.FindRoute(10)->missing_restoration_rooms,
              ElementsAre(0x99));
  const auto& hits = mixed.FindRoute(10)->missing_restoration_rubble;
  EXPECT_EQ(hits.size(), 1u);
  EXPECT_FALSE(hits.contains({0x99, room_b.objects.size() - 2}));
  EXPECT_TRUE(hits.contains({0x99, room_b.objects.size() - 1}));
  bool found = false;
  for (const auto& issue : mixed.network_findings) {
    if (issue.code == "missing_restoration_dock") {
      EXPECT_EQ(issue.x, 46);
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

TEST(MinecartRouteModelTest, SteeringFindsOnlyRubbleBeforeTheSideBumper) {
  MinecartRoomInput home;
  home.room_id = 0x89;
  home.objects.emplace_back(0x5A, 46, 34, 14, 0);
  home.custom_collision.SetOverride(34 * 64 + 46, 0xB7);
  home.sprites.emplace_back(kMinecartSpriteId, 23, 17, 10, 0);
  const std::vector<MinecartTrackStart> starts = {
      {10, 0x89, 9 * 512 + 46 * 8, 8 * 512 + 34 * 8}};
  MinecartRoomInput side;
  side.room_id = 0x99;
  side.objects.emplace_back(0x5A, 46, 0, 4, 0);
  side.objects.emplace_back(0x59, 46, 4, 4, 0);
  side.objects.emplace_back(kMinecartLooseRubbleObjectId, 52, 4,
                            kMinecartLooseRubbleSubtype, 0);
  side.custom_collision.SetOverride(8 * 64 + 46, 0xB8);
  side.custom_collision.SetOverride(4 * 64 + 54, 0xBA);
  for (uint8_t junction : {0xB6, 0xBE}) {
    SCOPED_TRACE(static_cast<int>(junction));
    side.custom_collision.SetOverride(4 * 64 + 46, junction);
    side.custom_collision.ClearOverride(4 * 64 + 48);
    const auto network = BuildMinecartNetworkModel({home, side}, starts);
    MinecartRideTraceOptions opts;
    opts.start_room_id = 0x89;
    opts.start_tile_x = 46;
    opts.start_tile_y = 34;
    opts.route_id = 10;
    const auto straight = TraceMinecartRide(network, opts);
    ASSERT_EQ(straight.outcome, MinecartRideOutcome::kReachedDock);
    EXPECT_EQ(straight.end_tile_y, 8);
    opts.turn_room = 0x99;
    opts.turn_x = 46;
    opts.turn_y = 4;
    opts.turn_dir = kMinecartDirEast;
    const auto east = TraceMinecartRide(network, opts);
    ASSERT_TRUE(east.blocking_rubble);
    EXPECT_EQ(east.blocking_rubble->object_index, 2u);
    const auto* route = network.FindRoute(10);
    ASSERT_NE(route, nullptr);
    EXPECT_THAT(route->missing_restoration_rooms, ElementsAre(0x99));
    EXPECT_TRUE(route->missing_restoration_rubble.contains({0x99, 2u}));

    // Same placement beyond an earlier stop cannot be reached by either wheel.
    side.custom_collision.SetOverride(4 * 64 + 48, 0xBA);
    const auto short_leg = BuildMinecartNetworkModel({home, side}, starts);
    ASSERT_NE(short_leg.FindRoute(10), nullptr);
    EXPECT_TRUE(short_leg.FindRoute(10)->missing_restoration_rubble.empty());
    const auto stopped = TraceMinecartRide(short_leg, opts);
    EXPECT_EQ(stopped.outcome, MinecartRideOutcome::kReachedDock);
    EXPECT_EQ(stopped.end_tile_x, 48);
  }
}

TEST(MinecartRouteModelTest, HalfCellStopKeepsExactDeparture) {
  MinecartRoomInput room;
  room.room_id = 0x77;
  room.objects.emplace_back(0x5A, 14, 10, 6, 0);
  room.custom_collision.SetOverride(11 * 64 + 14, 0xB7);
  room.custom_collision.SetOverride(22 * 64 + 14, 0xB8);
  auto network = BuildMinecartNetworkModel({room});
  MinecartRideTraceOptions opts;
  opts.start_room_id = room.room_id;
  opts.start_tile_x = 14;
  opts.start_tile_y = 11;
  const auto ride = TraceMinecartRide(network, opts);
  ASSERT_EQ(ride.outcome, MinecartRideOutcome::kReachedDock);
  ASSERT_GE(ride.steps.size(), 2u);
  EXPECT_EQ(ride.steps.front().tile_y, 11);
  EXPECT_EQ(ride.steps[1].tile_y, 12);
  EXPECT_EQ(ride.end_tile_y, 22);
}

TEST(MinecartRouteModelTest, JunctionDefaultsMatchCartWithNoSteering) {
  // Recorded CheckForPlayerInput results in N,S,W,E order. Include the
  // straight rail and crossing as controls against unintended turns.
  constexpr uint8_t n = kMinecartDirNorth, s = kMinecartDirSouth;
  constexpr uint8_t w = kMinecartDirWest, e = kMinecartDirEast;
  constexpr std::array<uint8_t, 4> incoming{n, s, w, e};
  struct Check {
    uint8_t tile;
    std::array<uint8_t, 4> outgoing;
  };
  constexpr Check checks[] = {
      {0xB1, {n, s, w, e}}, {0xB6, {n, s, w, e}}, {0xBB, {e, s, w, e}},
      {0xBC, {n, e, w, e}}, {0xBD, {n, s, w, n}}, {0xBE, {n, s, n, e}},
  };
  for (const auto& check : checks) {
    for (size_t i = 0; i < incoming.size(); ++i) {
      EXPECT_EQ(MinecartJunctionDefault(check.tile, incoming[i]),
                check.outgoing[i])
          << "tile " << +check.tile << ", " << MinecartDirName(incoming[i]);
    }
  }
}

TEST(MinecartRouteModelTest, SouthTDoesNotAutoSteerAroundBrokenEastArm) {
  MinecartNetworkModel model;
  auto& view = model.rooms[0x87];
  view.room_id = 0x87;
  auto& grid = view.rail_tiles_floor0;
  grid[46 * 64 + 44] = 0xB7;
  grid[48 * 64 + 44] = 0xBC;
  grid[48 * 64 + 42] = 0xB9;
  grid[48 * 64 + 46] = 0xBA;
  MinecartRideTraceOptions opts;
  opts.start_room_id = 0x87;
  opts.start_tile_x = 44;
  opts.start_tile_y = 46;
  const auto east = TraceMinecartRide(model, opts);
  ASSERT_EQ(east.outcome, MinecartRideOutcome::kReachedDock);
  EXPECT_EQ(east.end_tile_x, 46);
  grid[48 * 64 + 46] = 0;
  const auto broken = TraceMinecartRide(model, opts);
  EXPECT_EQ(broken.outcome, MinecartRideOutcome::kDerailOrDeadEnd);
  opts.turn_room = 0x87;
  opts.turn_x = 44;
  opts.turn_y = 48;
  opts.turn_dir = kMinecartDirWest;
  const auto west = TraceMinecartRide(model, opts);
  ASSERT_EQ(west.outcome, MinecartRideOutcome::kReachedDock);
  EXPECT_EQ(west.end_tile_x, 42);
}

TEST(MinecartRouteModelTest, OracleRouteThreeSwitchAndReturn) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS_ROUTE3");
  if (!path || !*path)
    GTEST_SKIP() << "Requires Oracle route 3 layout";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path).ok());
  const auto network = BuildMinecartNetworkModel(
      BuildMinecartRoomInputsFromRom(&rom, {0x77, 0x87, 0x88, 0x97}));
  const auto* route = network.FindRoute(3);
  ASSERT_NE(route, nullptr);
  ASSERT_TRUE(route->home_dock);
  const auto& dock = *route->home_dock;
  EXPECT_THAT(route->missing_restoration_rooms, IsEmpty());
  for (unsigned mask : {0u, 4u}) {
    SCOPED_TRACE(mask);
    MinecartRideTraceOptions opts;
    opts.start_room_id = dock.room_id;
    opts.start_tile_x = dock.tile_x;
    opts.start_tile_y = dock.tile_y;
    opts.start_floor = dock.layer;
    opts.route_id = 3;
    opts.switch_channel_mask = mask;
    const auto out = TraceMinecartRide(network, opts);
    ASSERT_EQ(out.outcome, MinecartRideOutcome::kReachedDock);
    EXPECT_EQ(out.end_room_id, mask ? 0x87 : 0x77);
    EXPECT_EQ(out.steps.size(), mask ? 46u : 72u);
    EXPECT_EQ(out.end_tile_x, mask ? 48 : 50);
    EXPECT_EQ(out.end_tile_y, mask ? 48 : 19);
    auto arrival = out;
    if (mask) {
      auto side = opts;
      side.start_room_id = out.end_room_id;
      side.start_tile_x = out.end_tile_x;
      side.start_tile_y = out.end_tile_y;
      side.start_floor = out.end_floor;
      const auto no_input = TraceMinecartRide(network, side);
      ASSERT_EQ(no_input.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(no_input.end_room_id, 0x97);
      EXPECT_EQ(no_input.end_tile_x, 16);
      EXPECT_EQ(no_input.end_tile_y, 12);
      EXPECT_EQ(no_input.steps.size(), 31u);
      side.turn_room = 0x87;
      side.turn_x = 44;
      side.turn_y = 48;
      side.turn_dir = kMinecartDirNorth;
      const auto home = TraceMinecartRide(network, side);
      ASSERT_EQ(home.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(home.end_room_id, 0x88);
      EXPECT_EQ(home.end_tile_x, 44);
      EXPECT_EQ(home.end_tile_y, 26);
      EXPECT_EQ(home.steps.size(), 46u);

      auto west = opts;
      west.turn_room = 0x87;
      west.turn_x = 44;
      west.turn_y = 48;
      west.turn_dir = kMinecartDirWest;
      arrival = TraceMinecartRide(network, west);
      ASSERT_EQ(arrival.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(arrival.end_room_id, 0x97);
      EXPECT_EQ(arrival.end_tile_x, 16);
      EXPECT_EQ(arrival.end_tile_y, 12);
      EXPECT_EQ(arrival.steps.size(), 72u);
    }
    opts.start_room_id = arrival.end_room_id;
    opts.start_tile_x = arrival.end_tile_x;
    opts.start_tile_y = arrival.end_tile_y;
    opts.start_floor = arrival.end_floor;
    if (mask) {
      const auto straight = TraceMinecartRide(network, opts);
      EXPECT_EQ(straight.outcome, MinecartRideOutcome::kReachedDock);
      EXPECT_EQ(straight.end_room_id, 0x87);
      EXPECT_EQ(straight.end_tile_x, 48);
      EXPECT_EQ(straight.end_tile_y, 48);
      EXPECT_EQ(straight.steps.size(), 31u);
      opts.turn_room = 0x87;
      opts.turn_x = 44;
      opts.turn_y = 48;
      opts.turn_dir = kMinecartDirNorth;
    }
    const auto back = TraceMinecartRide(network, opts);
    ASSERT_FALSE(back.steps.empty());
    EXPECT_EQ(back.steps.front().tile_y, arrival.end_tile_y);
    EXPECT_EQ(back.steps.size(), 72u);
    EXPECT_EQ(back.outcome, MinecartRideOutcome::kReachedDock);
    EXPECT_EQ(back.end_room_id, dock.room_id);
    EXPECT_EQ(back.end_tile_x, dock.tile_x);
    EXPECT_EQ(back.end_tile_y, dock.tile_y);
  }
}

TEST(MinecartEditOpsTest, ExpressControlIsNotSwitchChannelThirty) {
  Rom rom;
  Room room(0x87, &rom);
  room.GetSprites().emplace_back(0xAF, 23, 17, 0x1E, 0);
  auto network =
      BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
  EXPECT_EQ(network.FindChannel(30), nullptr);
  EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 2).ok());
  room.GetSprites()[0].set_subtype(2);
  EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 30).ok());
  EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 10).ok());
  EXPECT_TRUE(PlanSetSpriteSwitchChannel(room, 0, 3).ok());
}

TEST(MinecartEditOpsTest, FormSwitchKeepsToolAndUsesLogicalChannel) {
  Rom rom;
  Room room(0x87, &rom);
  for (int tool : {8, 16}) {
    room.GetSprites().clear();
    room.GetSprites().emplace_back(0xAF, 23, 17, tool + 2, 1);
    auto network =
        BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
    EXPECT_NE(network.FindChannel(2), nullptr);
    EXPECT_EQ(network.FindChannel(tool + 2), nullptr);
    auto edit = PlanSetSpriteSwitchChannel(room, 0, 5);
    ASSERT_TRUE(edit.ok());
    EXPECT_EQ(edit->front().subtype(), tool + 5);
    EXPECT_EQ(edit->front().layer(), 1);
    EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 7).ok());
    EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 24).ok());
    room.GetSprites().emplace_back(0xAF, 15, 9, 3, 0);
    EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 1, 2).ok());
  }
}

TEST(MinecartEditOpsTest, BombchuTargetNeverCountsAsChannelZero) {
  Rom rom;
  for (int id : {0xD7, 0xD9}) {
    Room room(id, &rom);
    room.GetSprites().emplace_back(0xAF, 12, 12, 0, 0);
    auto model =
        BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
    EXPECT_EQ(model.FindChannel(0), nullptr);
    EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, 2).ok());
    EXPECT_EQ(room.GetSprites()[0].subtype(), 0);
    room.GetSprites().emplace_back(0xAF, 16, 12, 0x0A, 0);
    room.GetSprites().emplace_back(0xAF, 16, 18, 0x13, 0);
    auto forms =
        BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
    EXPECT_NE(forms.FindChannel(2), nullptr);
    EXPECT_NE(forms.FindChannel(3), nullptr);
    EXPECT_TRUE(PlanSetSpriteSwitchChannel(room, 1, 0).ok());
    EXPECT_TRUE(PlanSetSpriteSwitchChannel(room, 2, 0).ok());
  }
  for (int id : {0x87, 0x97}) {
    Room room(id, &rom);
    room.GetSprites().emplace_back(0xAF, 12, 12, 0, 0);
    auto model =
        BuildMinecartNetworkModel({BuildMinecartRoomInputFromRoom(room)});
    EXPECT_NE(model.FindChannel(0), nullptr);
    EXPECT_TRUE(PlanSetSpriteSwitchChannel(room, 0, 2).ok());
  }
}

TEST(MinecartEditOpsTest, TrackKeepsRawChannelAndRefusesOverlordFlags) {
  Rom rom;
  Room room(0x87, &rom);
  room.GetSprites().emplace_back(0xB0, 22, 13, 2, 0);
  for (int reserved : {7, 15, 23, 31})
    EXPECT_FALSE(PlanSetSpriteSwitchChannel(room, 0, reserved).ok());
  auto edit = PlanSetSpriteSwitchChannel(room, 0, 10);
  ASSERT_TRUE(edit.ok());
  EXPECT_EQ(edit->front().subtype(), 10);
}

TEST(MinecartEditOpsTest, AttachAndMoveReturnDockPreserveOrderAndStarts) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  Room room(0x99, &rom);
  room.GetSprites().emplace_back(0x09, 5, 5, 0, 0);
  room.GetSprites().emplace_back(kMinecartSpriteId, 21, 24, 10, 0);  // (42,48)
  room.GetSprites().emplace_back(kMinecartSpriteId, 18, 24, 19,
                                 0);  // ore wagon
  room.GetTileObjects().emplace_back(0x59, 36, 48, 5, 0);
  room.custom_collision().SetOverride(48 * 64 + 42, 0xB9);

  std::vector<MinecartTrackStart> starts = {
      MinecartTrackStart{10, 0x89, 0x1270, 0x1110},
      MinecartTrackStart{19, 0x99, (0x99 & 15) * 512 + 36 * 8,
                         (0x99 >> 4) * 512 + 48 * 8},
  };

  // Refuses moving home dock (ore wagon route 19 in 0x99).
  EXPECT_FALSE(PlanMoveReturnDock(room, 36, 48, 38, 48, 19, 0xBA, starts).ok());

  // Unavailable or ambiguous starts must not make a dock movable.
  const auto blocked = [&](std::vector<MinecartTrackStart> rows) {
    const auto result =
        PlanMoveReturnDock(room, 42, 48, 44, 48, 10, 0xB9, rows);
    EXPECT_EQ(result.status().code(), absl::StatusCode::kFailedPrecondition);
  };
  blocked({});
  blocked({starts[1]});
  blocked({{10, 0, 0, 0}});
  blocked({{10, 0x89, 0, 0}});
  blocked({starts[0], starts[0]});
  blocked({{10, 0x89, 0x1271, 0x1110}});
  const MinecartTrackStart local_home{10, 0x99, 0x1300, 0x1380};
  blocked({local_home});  // start moved to (32,48) without its cart
  room.GetSprites().emplace_back(kMinecartSpriteId, 16, 24, 10, 0);
  const std::vector<MinecartTrackStart> local_rows{local_home};
  EXPECT_TRUE(
      PlanMoveReturnDock(room, 42, 48, 44, 48, 10, 0xB9, local_rows).ok());
  room.GetSprites().back().set_deleted(true);
  blocked(local_rows);
  room.GetSprites().pop_back();

  auto moved = PlanMoveReturnDock(room, 42, 48, 44, 48, 10, 0xB9, starts);
  ASSERT_TRUE(moved.ok()) << moved.status();
  ASSERT_EQ(moved->sprites_after.size(), 3u);
  EXPECT_EQ(moved->sprites_after[0].id(), 0x09);
  EXPECT_EQ(moved->sprites_after[1].subtype(), 10);
  EXPECT_EQ(moved->sprites_after[1].x() * 2, 44);
  EXPECT_EQ(moved->sprites_after[1].y() * 2, 48);
  EXPECT_EQ(moved->sprites_after[2].subtype(), 19);
  EXPECT_FALSE(moved->collision_after.HasOverride(48 * 64 + 42));
  EXPECT_EQ(moved->collision_after.tiles[48 * 64 + 44], 0xB9);
  EXPECT_TRUE(starts[0].room_id == 0x89);  // start table untouched
}

TEST(MinecartEditOpsTest,
     CenterlineStrokePreservesOutsideTilesAndAsksCrossings) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  Room room(0x89, &rom);
  room.GetTileObjects().emplace_back(0x59, 10, 20, 4, 0);  // E-W: x=10..18,y=20
  room.GetTileObjects().emplace_back(0x01, 4, 4, 0, 0);    // Unrelated prop
  room.custom_collision().SetOverride(5 * 64 + 5, 0xB7);   // Outside stroke

  std::vector<std::pair<int, int>> path = {{14, 16}, {14, 24}};
  auto ask_plan = PlanRailCenterlineStroke(room, path, RailStrokeStyle::kFloor,
                                           RailCrossingPolicy::kAskAmbiguous);
  ASSERT_TRUE(ask_plan.ok()) << ask_plan.status();
  EXPECT_THAT(ask_plan->ambiguous_crossings,
              ElementsAre(std::make_pair(14, 20)));

  auto junc_plan = PlanRailCenterlineStroke(room, path, RailStrokeStyle::kFloor,
                                            RailCrossingPolicy::kJunction);
  ASSERT_TRUE(junc_plan.ok()) << junc_plan.status();
  EXPECT_THAT(junc_plan->ambiguous_crossings, IsEmpty());
  EXPECT_EQ(junc_plan->collision_after.tiles[20 * 64 + 14], 0xB6);  // 4-way
  EXPECT_EQ(junc_plan->collision_after.tiles[5 * 64 + 5], 0xB7);    // preserved
}

TEST(MinecartRouteModelTest, InteractiveSlotCountMatchesManipulableTable) {
  MinecartRoomInput input;
  input.room_id = 0x89;
  // 0x071 floor tiles / pits consume 0 manipulable slots.
  input.objects.emplace_back(0x071, 4, 4, 10, 0);
  // 0x095 size 1 -> 2 slots; 0x0BC size 0 -> 1 slot; 0xFAC -> 4 slots;
  // 0x6E sub 2 -> 1 slot. Total = 8/16 slots.
  input.objects.emplace_back(0x095, 10, 10, 1, 0);
  input.objects.emplace_back(0x0BC, 14, 10, 0, 0);
  input.objects.emplace_back(0xFAC, 20, 10, 0, 0);
  input.objects.emplace_back(kMinecartLooseRubbleObjectId, 24, 10,
                             kMinecartLooseRubbleSubtype, 0);

  auto model = BuildMinecartNetworkModel({input});
  const auto* view = model.FindRoom(0x89);
  ASSERT_NE(view, nullptr);
  EXPECT_EQ(view->interactive_slot_count, 8);
  ASSERT_EQ(view->roadblocks.size(), 1u);
  EXPECT_EQ(view->roadblocks[0].interactive_slot_index, 7);
  EXPECT_TRUE(view->roadblocks[0].is_registered_rubble);
}

TEST(MinecartRouteModelTest,
     Departing2x2PaintedStopAndArrivingHalfCellOddYStopSucceed) {
  // Departing East from a 2x2-painted stop block (18..19, 46..47) = 0xB9 must
  // not collide with (19,46) at step_idx == 0 and should reach (26,46) = 0xBA.
  MinecartRoomInput room_depart;
  room_depart.room_id = 0x78;
  room_depart.objects.emplace_back(0x59, 18, 46, 5, 0);
  for (int dy = 0; dy < 2; ++dy) {
    for (int dx = 0; dx < 2; ++dx) {
      room_depart.custom_collision.SetOverride((46 + dy) * 64 + (18 + dx),
                                               0xB9);
    }
  }
  room_depart.custom_collision.SetOverride(46 * 64 + 26, 0xBA);

  // Approaching a half-cell odd-Y stop (8,41) = 0xB7 heading North from (8,42)
  // stops cleanly at (8,41) with kReachedDock.
  MinecartRoomInput room_half;
  room_half.room_id = 0x97;
  room_half.objects.emplace_back(0x5A, 8, 42, 4, 0);
  room_half.custom_collision.SetOverride(48 * 64 + 8, 0xB8);
  room_half.custom_collision.SetOverride(41 * 64 + 8, 0xB7);

  auto network = BuildMinecartNetworkModel({room_depart, room_half});

  MinecartRideTraceOptions depart_opts;
  depart_opts.start_room_id = 0x78;
  depart_opts.start_tile_x = 18;
  depart_opts.start_tile_y = 46;
  depart_opts.start_dir = kMinecartDirEast;
  auto depart_res = TraceMinecartRide(network, depart_opts);
  EXPECT_EQ(depart_res.outcome, MinecartRideOutcome::kReachedDock);
  EXPECT_EQ(depart_res.end_tile_x, 26);
  EXPECT_EQ(depart_res.end_tile_y, 46);
  EXPECT_THAT(depart_res.issues, IsEmpty());

  MinecartRideTraceOptions half_opts;
  half_opts.start_room_id = 0x97;
  half_opts.start_tile_x = 8;
  half_opts.start_tile_y = 48;
  half_opts.start_dir = kMinecartDirNorth;
  auto half_res = TraceMinecartRide(network, half_opts);
  EXPECT_EQ(half_res.outcome, MinecartRideOutcome::kReachedDock);
  EXPECT_EQ(half_res.end_tile_x, 8);
  EXPECT_EQ(half_res.end_tile_y, 41);
  EXPECT_THAT(half_res.issues, IsEmpty());
}

}  // namespace
}  // namespace yaze::zelda3
