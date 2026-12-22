#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_action_route.h"
#include "zelda3/dungeon/dungeon_kit_route.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cli/handlers/game/minecart_commands.h"
#include "cli/service/resources/command_context.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

using ::testing::HasSubstr;

// Helper: build a room surrounded by a 4-tile solid masonry perimeter
// (x in [0..3] U [60..63], y in [0..3] U [60..63]) and dry walkable floor
// (0x00) inside.
DungeonPathRoomInput MakeWalledFloorRoom(int room_id) {
  DungeonPathRoomInput room;
  room.room_id = room_id;
  room.has_collision_maps = true;
  room.upper_collision.fill(0x00);
  room.lower_collision.fill(0x01);
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 64; ++x) {
      if (x < 4 || x >= 60 || y < 4 || y >= 60) {
        room.upper_collision[static_cast<size_t>(y * 64 + x)] = 0x01;
      }
    }
  }
  return room;
}

void FillRectAttr(DungeonPathRoomInput& room, int x0, int y0, int x1, int y1,
                  uint8_t attr) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      if (x >= 0 && x < 64 && y >= 0 && y < 64) {
        room.upper_collision[static_cast<size_t>(y * 64 + x)] = attr;
      }
    }
  }
}

void SetRail(DungeonPathRoomInput& room, int x, int y, uint8_t tile) {
  room.custom_collision.SetOverride(static_cast<size_t>(y * 64 + x), tile);
}

void AddHorizRail(DungeonPathRoomInput& room, int x0, int x1, int y,
                  bool cap_west, bool cap_east) {
  for (int x = x0; x <= x1; ++x) {
    uint8_t tile = 0xB0;
    if (cap_west && x == x0) {
      tile = 0xB9;
    } else if (cap_east && x == x1) {
      tile = 0xBA;
    }
    SetRail(room, x, y, tile);
  }
  for (int x = x0; x <= x1; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x),
                              static_cast<uint8_t>(y), 7, 0);
  }
}

void AddVertRail(DungeonPathRoomInput& room, int x, int y0, int y1,
                 bool cap_north, bool cap_south) {
  for (int y = y0; y <= y1; ++y) {
    uint8_t tile = 0xB1;
    if (cap_north && y == y0) {
      tile = 0xB7;
    } else if (cap_south && y == y1) {
      tile = 0xB8;
    }
    SetRail(room, x, y, tile);
  }
  for (int y = y0; y <= y1; y += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x),
                              static_cast<uint8_t>(y), 6, 0);
  }
}

Room::Door MakeDoor(uint8_t position, DoorDirection dir, uint8_t raw_type) {
  const uint8_t b1 = static_cast<uint8_t>(((position & 0x0F) << 4) |
                                          (static_cast<uint8_t>(dir) & 0x03));
  return Room::Door::FromRomBytes(b1, raw_type);
}

int CountFindings(const std::vector<DungeonPathAuditFinding>& findings,
                  const std::string& code) {
  int count = 0;
  for (const auto& f : findings) {
    if (f.code == code) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// 1. Cart bypass on foot vs wide chasm requiring cart
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, OneExitApertureRetainsFrameLayerAndHasNoGridTarget) {
  for (int frame : {0x00, 0x02}) {
    auto room = MakeWalledFloorRoom(0x31);
    room.doors = {MakeDoor(10, DoorDirection::South, 0x12),
                  MakeDoor(10, DoorDirection::South, frame)};
    const auto report = AuditDungeonPaths({room});
    ASSERT_EQ(report.rooms.size(), 1u);
    int apertures = 0;
    for (const auto& p : report.rooms[0].portals) {
      if (p.kind != "door")
        continue;
      ++apertures;
      EXPECT_EQ(p.door_type, frame);
      EXPECT_EQ(p.layer, frame == 0x02 ? 1 : 0);
      EXPECT_EQ(p.target_room_id, -1);
    }
    EXPECT_EQ(apertures, 1);
  }
}

TEST(DungeonKitRouteTest, CompiledDoorReplacesRatherThanAddsAGridRoute) {
  auto source = MakeWalledFloorRoom(0x01);
  auto actual = MakeWalledFloorRoom(0x50);
  auto adjacent = MakeWalledFloorRoom(0x11);
  source.doors = {MakeDoor(10, DoorDirection::South, 0x16),
                  MakeDoor(10, DoorDirection::South, 0x00)};
  actual.doors = adjacent.doors = {MakeDoor(4, DoorDirection::North, 0x00)};
  source.door_targets[1] = 0x50;
  actual.door_targets[0] = 0x01;
  FillRectAttr(source, 31, 60, 32, 63, 0);
  FillRectAttr(adjacent, 31, 0, 32, 3, 0);
  auto check = [&](int destination, KitRouteStatus expected) {
    DungeonKitRouteQuery query{.from = {.room = 0x01, .x = 31, .y = 48},
                               .to = {.room = destination, .x = 31, .y = 12}};
    const auto route = FindDungeonKitRoute({source, adjacent, actual}, query);
    ASSERT_TRUE(route.ok()) << route.status();
    EXPECT_EQ(route->status, expected);
  };
  check(0x50, KitRouteStatus::kPotentialRoute);
  check(0x11, KitRouteStatus::kAbsentInModel);
  actual.door_targets[0] = -1;
  check(0x50, KitRouteStatus::kAbsentInModel);
  source.door_targets[1] = -1;
  check(0x11, KitRouteStatus::kAbsentInModel);
}

TEST(DungeonKitRouteTest, ExitBlocksBothExplicitDoorAndOpenBorderShortcuts) {
  auto upper = MakeWalledFloorRoom(0x31);
  auto lower = MakeWalledFloorRoom(0x41);
  upper.doors = {MakeDoor(10, DoorDirection::South, 0)};
  lower.doors = {MakeDoor(4, DoorDirection::North, 0)};
  DungeonKitRouteQuery query{.from = {.room = 0x31, .x = 31, .y = 48},
                             .to = {.room = 0x41, .x = 31, .y = 12}};
  auto check = [&](KitRouteStatus expected) {
    const auto route = FindDungeonKitRoute({upper, lower}, query);
    ASSERT_TRUE(route.ok()) << route.status();
    EXPECT_EQ(route->status, expected);
  };
  check(KitRouteStatus::kPotentialRoute);
  upper.doors.push_back(MakeDoor(10, DoorDirection::South, 0x12));
  check(KitRouteStatus::kAbsentInModel);
  FillRectAttr(upper, 31, 60, 32, 63, 0);
  FillRectAttr(lower, 31, 0, 32, 3, 0);
  check(KitRouteStatus::kAbsentInModel);
  std::swap(query.from, query.to);
  check(KitRouteStatus::kAbsentInModel);
  upper.doors.pop_back();
  check(KitRouteStatus::kPotentialRoute);
}

TEST(DungeonKitRouteTest, WalksAroundPitWithCartAndFeatherWithheld) {
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 24, 40, 31, 59, 0x20);
  AddHorizRail(room, 14, 42, 48, true, true);
  DungeonKitRouteQuery query{.from = {.room = 0x97, .x = 12, .y = 48},
                             .to = {.room = 0x97, .x = 45, .y = 48},
                             .inventory = {"cart", "feather"},
                             .withheld = {"cart", "feather"}};
  auto result = FindDungeonKitRoute({room}, query);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->status, KitRouteStatus::kPotentialRoute);
  ASSERT_GT(result->witness.size(), 1u);
  EXPECT_EQ(result->witness.back().x, 45);
  EXPECT_TRUE(
      std::all_of(result->witness.begin() + 1, result->witness.end(),
                  [](const auto& step) { return step.mode == "foot"; }));
  EXPECT_TRUE(std::any_of(result->witness.begin(), result->witness.end(),
                          [](const auto& step) { return step.y <= 38; }));
}

TEST(DungeonKitRouteTest, CartAndFeatherHaveIndependentEdges) {
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 28, 4, 33, 59, 0x20);
  AddHorizRail(room, 14, 42, 48, true, true);
  DungeonKitRouteQuery query{.from = {.room = 0x97, .x = 10, .y = 48},
                             .to = {.room = 0x97, .x = 46, .y = 48},
                             .inventory = {"cart", "feather"},
                             .withheld = {"feather"}};
  auto route = [&](KitRouteStatus expected) {
    auto result = FindDungeonKitRoute({room}, query);
    EXPECT_TRUE(result.ok()) << result.status();
    if (!result.ok())
      return std::set<std::string>{};
    EXPECT_EQ(result->status, expected);
    std::set<std::string> actions;
    for (const auto& step : result->witness)
      actions.insert(step.mode);
    return actions;
  };
  EXPECT_TRUE(route(KitRouteStatus::kPotentialRoute).count("board_cart"));
  query.withheld = {"cart"};
  route(KitRouteStatus::kAbsentInModel);
  // An additional two-tile chasm after the boarding/disembarkation points
  // requires a separate jump. Neither item alone now reaches the goal.
  FillRectAttr(room, 49, 4, 50, 59, 0x20);
  query.to.x = 54;
  query.withheld = {"feather"};
  route(KitRouteStatus::kAbsentInModel);
  query.withheld.clear();
  const auto actions = route(KitRouteStatus::kPotentialRoute);
  EXPECT_TRUE(actions.count("feather_jump"));
  EXPECT_TRUE(actions.count("board_cart"));
  EXPECT_TRUE(actions.count("dismount_cart"));
  query.withheld = {"feather"};
  query.inventory.insert("goron_mask");
  route(KitRouteStatus::kUnknown);
}

TEST(DungeonKitRouteTest, MissingCollisionAndAmbiguousPortalsDoNotSupplyPaths) {
  auto room = MakeWalledFloorRoom(0x97);
  DungeonKitRouteQuery query{.from = {.room = 0x97, .x = 10, .y = 10},
                             .to = {.portal = "not-present"}};
  EXPECT_FALSE(FindDungeonKitRoute({room}, query).ok());
  room.has_collision_maps = false;
  auto result = FindDungeonKitRoute({room}, query);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->status, KitRouteStatus::kUnknown);
  EXPECT_EQ(result->missing_collision_rooms, (std::vector<int>{0x97}));
}

TEST(DungeonPathAuditTest, DetectsCartBypassOnFootAroundPitWithWitnessPath) {
  // Room 0x97 style: horizontal rail bridges a pit at x=24..31, y=40..54,
  // but rows y=20..39 are dry sand so Link can walk around the pit on foot!
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 24, 40, 31, 59, 0x20);  // Pit on bottom half only
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 1);
  for (const auto& finding : audit.findings)
    if (finding.code == "cart_bypass_on_foot")
      EXPECT_EQ(finding.severity, MinecartAuditSeverity::kWarning);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability, PathCapability::kFoot);
  EXPECT_TRUE(audit.portal_pairs[0].cart_connected);
  EXPECT_TRUE(audit.portal_pairs[0].cart_crosses_hazard);
  EXPECT_FALSE(audit.portal_pairs[0].witness_path.empty());
  EXPECT_EQ(audit.portal_pairs[0].witness_path.front().mode, "start");
}

TEST(DungeonPathAuditTest, FourTileFullChasmRequiresCartWithZeroBypasses) {
  // Seal the entire north-south corridor with a 4-tile-wide chasm (x=28..31,
  // 32px) from wall to wall: foot blocked, Roc's Feather (span=3) blocked,
  // minecart required!
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 28, 4, 31, 59, 0x20);  // 4-tile chasm (32px)
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;
  const auto report = AuditDungeonPaths({room}, opts);
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "unreachable_portal"), 0);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(audit.portal_pairs[0].cart_crosses_hazard);
  EXPECT_FALSE(audit.portal_pairs[0].witness_path.empty());
}

TEST(DungeonPathAuditTest,
     SparseVisualStraightTrackCoastsOverWideChasmMatchingOracleRuntime) {
  // Real Oracle rooms (e.g. $097/$098) place custom collision stops at the
  // ends and rely on visual 0x31 straight track objects across the chasm.
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 20, 4, 35, 59, 0x20);  // 16-tile wide chasm
  for (int x = 14; x <= 42; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x), 48,
                              (x >= 20 && x <= 34) ? 0 : 7, 0);
  }
  // Sparse collision: only StopWest (14,48) and StopEast (42,48).
  SetRail(room, 14, 48, 0xB9);
  SetRail(room, 42, 48, 0xBA);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "unreachable_portal"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_with_feather"),
            0);
  ASSERT_EQ(report.rooms[0].portal_pairs.size(), 1u);
  EXPECT_EQ(report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_connected);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_crosses_hazard);
}

TEST(DungeonPathAuditTest,
     EvenAnchorCornerWithSparseStraightRunConnectsAcrossChasm) {
  // Reproduce preview_097_v4 topology: horizontal sparse track from (48,48)
  // across a 4-tile chasm to even-anchor CornerBL (8,48) [8..9, 48..49], then
  // north to StopNorth (8,41), with NW canyon pinch sealing the BL pocket.
  auto room = MakeWalledFloorRoom(0x97);
  FillRectAttr(room, 14, 4, 17, 59, 0x20);  // 4-tile chasm sealing west pocket
  for (int x = 10; x <= 48; x += 2) {
    room.objects.emplace_back(0x31, static_cast<uint8_t>(x), 48, 0, 0);
  }
  room.objects.emplace_back(0x31, 8, 48, 10, 0);  // CornerBL (N, E)
  // Overlapping 1-tile (41,42) then 44, 46 pieces cover y=41..47 contiguously
  // (matching the real $097 west spur layout).
  for (int y : {41, 42, 44, 46}) {
    room.objects.emplace_back(0x31, 8, static_cast<uint8_t>(y), 6, 0);
  }
  // Sparse collision: StopEast (48,48), CornerBL (8,48), StopNorth (8,41).
  SetRail(room, 48, 48, 0xBA);
  SetRail(room, 8, 48, 0xB3);
  SetRail(room, 8, 41, 0xB7);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "unreachable_portal"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.rooms[0].findings, "cart_bypass_with_feather"),
            0);
  ASSERT_EQ(report.rooms[0].portal_pairs.size(), 1u);
  EXPECT_EQ(report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_connected);
  EXPECT_TRUE(report.rooms[0].portal_pairs[0].cart_crosses_hazard);
}

// ---------------------------------------------------------------------------
// 2. Roc's Feather bypass boundary (3-tile pit jumpable vs 4-tile chasm)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsCartBypassWithFeatherOnThreeTilePit) {
  // 3-tile pit (x=28..30, 24px) blocks walking on foot, but is jumpable with
  // Roc's Feather (default --feather-span=3).
  auto room = MakeWalledFloorRoom(0x87);
  FillRectAttr(room, 28, 4, 30, 59, 0x20);  // 3-tile pit (24px)
  AddHorizRail(room, 14, 42, 48, /*cap_west=*/true, /*cap_east=*/true);

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;
  const auto report = AuditDungeonPaths({room}, opts);
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 1);
  ASSERT_EQ(audit.portal_pairs.size(), 1u);
  EXPECT_EQ(audit.portal_pairs[0].min_capability, PathCapability::kFootFeather);

  bool saw_feather_jump = false;
  for (const auto& step : audit.portal_pairs[0].witness_path) {
    if (step.mode == "feather_jump") {
      saw_feather_jump = true;
      break;
    }
  }
  EXPECT_TRUE(saw_feather_jump);

  // Reducing --feather-span to 2 makes the 3-tile pit cart-only!
  opts.feather_span_tiles = 2;
  const auto tight_report = AuditDungeonPaths({room}, opts);
  EXPECT_EQ(
      CountFindings(tight_report.rooms[0].findings, "cart_bypass_with_feather"),
      0);
  EXPECT_EQ(tight_report.rooms[0].portal_pairs[0].min_capability,
            PathCapability::kFootFeatherCart);
}

// ---------------------------------------------------------------------------
// 3. Unreachable portal detection
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsBoxedOffUnreachableStairPortal) {
  // Reproduce $077 NW blocks boxing off Stair A (7,4) from the rest of the room.
  auto room = MakeWalledFloorRoom(0x77);
  // Solid wall ring around NW corner (4..12, 4..12) sealing the stair inside.
  FillRectAttr(room, 4, 12, 13, 13, 0x01);
  FillRectAttr(room, 12, 4, 13, 13, 0x01);
  // Place stair object 0x138 (spiral stair) at (6,6) and a chest at (30,30).
  room.objects.emplace_back(0x138, 6, 6, 0, 0);
  room.objects.emplace_back(0xF99, 30, 30, 0, 0);
  room.objects.emplace_back(0xF99, 40, 30, 0, 0);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  EXPECT_GE(CountFindings(report.rooms[0].findings, "unreachable_portal"), 1);

  bool stair_unreachable = false;
  for (const auto& f : report.rooms[0].findings) {
    if (f.code == "unreachable_portal" &&
        f.from_portal_id.find("stair") != std::string::npos) {
      stair_unreachable = true;
      break;
    }
  }
  EXPECT_TRUE(stair_unreachable);
}

TEST(DungeonPathAuditTest, PortalTargetsFollowReplayedObjectSlotsAcrossLayers) {
  auto room = MakeWalledFloorRoom(0xcc);
  // The collision replay assigns the primary-list stair slot 0 before the
  // BG2 stair slot 1, regardless of their position in this live document.
  room.objects.emplace_back(0x138, 10, 10, 0, 1);
  room.objects.emplace_back(0x001, 8, 30, 0, 0);
  room.objects.emplace_back(0x138, 20, 20, 0, 0);
  room.objects.emplace_back(0x139, 30, 30, 0, 0);
  room.stair_targets = {0xdc, 0x12f, 0xab, -1};
  room.stair_slots_by_object = {1, -1, 0, -1};
  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  std::vector<int> targets;
  for (const auto& portal : report.rooms.front().portals) {
    if (portal.kind == "stair")
      targets.push_back(portal.target_room_id);
  }
  EXPECT_THAT(targets, ::testing::ElementsAre(0x12f, 0xdc, -1));
}

// ---------------------------------------------------------------------------
// 4. OOSD 0x80 (minecart.portal_open) & 0x81 (minecart.portal_shutter)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest,
     IntraRoomOosd081ShutterBlocksFootAndFeatherButAllowsCart) {
  // Horizontal inner wall at y=28..37 splits the room into North and South
  // halves. Place an inner North-facing OOSD 0x81 cart-only shutter at pos 6
  // (anchor x=14, y=36 -> aperture x=15..16) with vertical rail on x=16 from
  // y=16..50.
  auto room = MakeWalledFloorRoom(0x98);
  FillRectAttr(room, 4, 28, 59, 37, 0x01);  // Solid inner quadrant wall
  room.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::North,
                                kOosdMinecartPortalShutterDoorType));
  // North rail segment (16, 16..27) and South rail segment (16, 38..50)
  // approaching the 0x81 inner shutter on-axis (x=16 in [14..16]).
  AddVertRail(room, 16, 16, 27, /*cap_north=*/true, /*cap_south=*/false);
  AddVertRail(room, 16, 38, 50, /*cap_north=*/false, /*cap_south=*/true);

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  EXPECT_EQ(CountFindings(audit.findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(audit.findings, "cart_bypass_with_feather"), 0);

  // StopNorth (16,16) <-> StopSouth (16,50) MUST require cart!
  bool checked_pair = false;
  for (const auto& pair : audit.portal_pairs) {
    if (pair.from_portal_id.find("stop_0xB7") != std::string::npos &&
        pair.to_portal_id.find("stop_0xB8") != std::string::npos) {
      checked_pair = true;
      EXPECT_EQ(pair.min_capability, PathCapability::kFootFeatherCart);
      EXPECT_TRUE(pair.cart_connected);
      EXPECT_TRUE(pair.cart_crosses_hazard);
    }
  }
  EXPECT_TRUE(checked_pair);
}

TEST(DungeonPathAuditTest,
     IntraRoomOosd080OpenPortalAllowsFootUnlessProtectedByChasm) {
  // Same inner wall at y=28..37, but with OOSD 0x80 (minecart.portal_open) on
  // dry sand (no pit) -> Link can walk straight through the open archway on
  // foot, triggering cart_bypass_on_foot!
  auto room = MakeWalledFloorRoom(0x98);
  FillRectAttr(room, 4, 28, 59, 37, 0x01);
  room.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::North,
                                kOosdMinecartPortalOpenDoorType));
  AddVertRail(room, 16, 16, 27, /*cap_north=*/true, /*cap_south=*/false);
  AddVertRail(room, 16, 38, 50, /*cap_north=*/false, /*cap_south=*/true);

  const auto dry_report = AuditDungeonPaths({room});
  ASSERT_EQ(dry_report.rooms.size(), 1u);
  EXPECT_EQ(CountFindings(dry_report.rooms[0].findings, "door_cart_mismatch"),
            0);
  EXPECT_GE(CountFindings(dry_report.rooms[0].findings, "cart_bypass_on_foot"),
            1);

  // Now protect the north approach of the 0x80 archway with a 4-tile pit
  // (y=22..25) -> foot & Feather are blocked; cart is required!
  FillRectAttr(room, 4, 22, 59, 25, 0x20);
  const auto pit_report = AuditDungeonPaths({room});
  EXPECT_EQ(CountFindings(pit_report.rooms[0].findings, "cart_bypass_on_foot"),
            0);
  EXPECT_EQ(
      CountFindings(pit_report.rooms[0].findings, "cart_bypass_with_feather"),
      0);
}

TEST(DungeonPathAuditTest,
     InterRoomPairedOosd081ShuttersAllowCartAcrossBorderAndBlockFoot) {
  // Room 0x97 (West) <-> Room 0x98 (East) paired on y=48 (E pos 8 <-> W pos 2,
  // aperture y=48..49) via OOSD 0x81 cart-only shutters.
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r97, 46, 58, 48, /*cap_west=*/true, /*cap_east=*/false);

  auto r98 = MakeWalledFloorRoom(0x98);
  r98.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r98, 4, 18, 48, /*cap_west=*/false, /*cap_east=*/true);

  const auto report = AuditDungeonPaths({r97, r98});
  ASSERT_EQ(report.rooms.size(), 2u);
  EXPECT_EQ(CountFindings(report.all_findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_with_feather"), 0);

  // Verify inter-room summary shows room 0x98's door is reachable ONLY via
  // cart from room 0x97!
  bool found_cart_crossing = false;
  for (const auto& pair : report.inter_room_pairs) {
    if (pair.from_room_id == 0x97 && pair.to_room_id == 0x98 &&
        pair.min_capability == PathCapability::kFootFeatherCart) {
      found_cart_crossing = true;
      break;
    }
  }
  EXPECT_TRUE(found_cart_crossing);
}

// ---------------------------------------------------------------------------
// 5. Door <-> Cart mismatch checks
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest, DetectsDoorCartMismatchForNonPortalAndMisaligned) {
  // Case A: Rail runs directly into a vanilla NormalDoor (0x00) at E pos 8
  // (anchor x=58, y=47 -> aperture y=48..49).
  auto r_vanilla = MakeWalledFloorRoom(0x97);
  r_vanilla.doors.push_back(
      MakeDoor(/*position=*/8, DoorDirection::East, 0x00));
  AddHorizRail(r_vanilla, 50, 62, 48, /*cap_west=*/true, /*cap_east=*/false);

  const auto rep_a = AuditDungeonPaths({r_vanilla});
  EXPECT_GE(CountFindings(rep_a.rooms[0].findings, "door_cart_mismatch"), 1);

  // Case B: OOSD 0x81 shutter at E pos 8 (aperture y=48..49) with NO rail.
  auto r_no_rail = MakeWalledFloorRoom(0x98);
  r_no_rail.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                                     kOosdMinecartPortalShutterDoorType));
  const auto rep_b = AuditDungeonPaths({r_no_rail});
  EXPECT_GE(CountFindings(rep_b.rooms[0].findings, "door_cart_mismatch"), 1);

  // Case C: Outer 0x81 shutter in 0x97 paired with vanilla 0x00 door in 0x98.
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East,
                               kOosdMinecartPortalShutterDoorType));
  AddHorizRail(r97, 46, 58, 48, /*cap_west=*/true, /*cap_east=*/false);

  auto r98 = MakeWalledFloorRoom(0x98);
  r98.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West, 0x00));

  const auto rep_c = AuditDungeonPaths({r97, r98});
  EXPECT_GE(CountFindings(rep_c.rooms[0].findings, "door_cart_mismatch"), 1);
}

// ---------------------------------------------------------------------------
// 5b. Room edge ring (Z2): attr 0x00 outside a room's walls is not a walkway
// ---------------------------------------------------------------------------

const DungeonPortalPairSummary* FindPair(const RoomPathAudit& audit,
                                         const std::string& a,
                                         const std::string& b) {
  for (const auto& pair : audit.portal_pairs) {
    const bool ab = pair.from_portal_id.find(a) != std::string::npos &&
                    pair.to_portal_id.find(b) != std::string::npos;
    const bool ba = pair.from_portal_id.find(b) != std::string::npos &&
                    pair.to_portal_id.find(a) != std::string::npos;
    if (ab || ba) {
      return &pair;
    }
  }
  return nullptr;
}

TEST(DungeonPathAuditTest, EdgeRingOutsideWallsDoesNotJoinPockets) {
  // Two pockets split by a wall from the N wall to the S wall. Each has a
  // gap in the S wall down to the room edge. Rows/cols 0-1 and 62-63 are
  // attr 0x00 (nothing drawn outside the walls), so a witness used to walk
  // out of pocket A's gap, along rows 62-63 and in through pocket B's gap.
  // In game the edge starts a transition, so the pockets must stay apart.
  DungeonPathRoomInput room;
  room.room_id = 0x4A;
  room.has_collision_maps = true;
  room.upper_collision.fill(0x00);
  room.lower_collision.fill(0x01);
  FillRectAttr(room, 2, 2, 61, 3, 0x01);           // N wall
  FillRectAttr(room, 2, 60, 61, 61, 0x01);         // S wall
  FillRectAttr(room, 2, 2, 3, 61, 0x01);           // W wall
  FillRectAttr(room, 60, 2, 61, 61, 0x01);         // E wall
  FillRectAttr(room, 30, 2, 33, 61, 0x01);         // divider
  FillRectAttr(room, 8, 60, 11, 61, 0x00);         // pocket A gap
  FillRectAttr(room, 44, 60, 47, 61, 0x00);        // pocket B gap
  room.objects.emplace_back(0xF99, 16, 30, 0, 0);  // chest_0 in A
  room.objects.emplace_back(0xF99, 48, 30, 0, 0);  // chest_1 in B

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];

  const auto* chests = FindPair(audit, "chest_0", "chest_1");
  ASSERT_NE(chests, nullptr);
  EXPECT_EQ(chests->min_capability, PathCapability::kUnreachable);

  // The gaps stay real exits, each only from its own pocket. The 0x00 ring
  // elsewhere on the edges is not an opening.
  const auto* a_exit = FindPair(audit, "chest_0", "border_S[8..11]");
  ASSERT_NE(a_exit, nullptr);
  EXPECT_EQ(a_exit->min_capability, PathCapability::kFoot);
  const auto* b_exit = FindPair(audit, "chest_1", "border_S[44..47]");
  ASSERT_NE(b_exit, nullptr);
  EXPECT_EQ(b_exit->min_capability, PathCapability::kFoot);
  const auto* cross = FindPair(audit, "chest_0", "border_S[44..47]");
  ASSERT_NE(cross, nullptr);
  EXPECT_EQ(cross->min_capability, PathCapability::kUnreachable);
  for (const auto& portal : audit.portals) {
    if (portal.kind == "border_opening") {
      EXPECT_TRUE(portal.id.find("border_S[8..11]") != std::string::npos ||
                  portal.id.find("border_S[44..47]") != std::string::npos)
          << portal.id;
    }
  }

  // No witness moves along the edge band.
  for (const auto& pair : audit.portal_pairs) {
    for (size_t i = 1; i < pair.witness_path.size(); ++i) {
      const auto& p0 = pair.witness_path[i - 1];
      const auto& p1 = pair.witness_path[i];
      if (p0.room_id != p1.room_id) {
        continue;
      }
      const bool both_low_y = p0.y < 2 && p1.y < 2;
      const bool both_high_y = p0.y >= 61 && p1.y >= 61;
      const bool both_low_x = p0.x < 2 && p1.x < 2;
      const bool both_high_x = p0.x >= 61 && p1.x >= 61;
      EXPECT_FALSE((p0.x != p1.x && (both_low_y || both_high_y)) ||
                   (p0.y != p1.y && (both_low_x || both_high_x)))
          << pair.from_portal_id << " -> " << pair.to_portal_id << " step "
          << i;
    }
  }
}

TEST(DungeonPathAuditTest, KitDoorFrameRowAndLockedDoorApproachFromInside) {
  // Shaped like $4A/$DB: a grand exit whose doorway (8E) rows 59-63 sit
  // under a one-row kit frame wall (row 58, attr 01), and a locked N key
  // door (F0 rows 5-6) with the 0x00 ring outside it. In game Link walks
  // from the exit through row 58 (LakeSnes $DB) and reaches the key door
  // from the room side.
  DungeonPathRoomInput room;
  room.room_id = 0x4A;
  room.has_collision_maps = true;
  room.upper_collision.fill(0x00);
  room.lower_collision.fill(0x01);
  FillRectAttr(room, 2, 4, 61, 6, 0x01);    // N wall
  FillRectAttr(room, 2, 58, 61, 61, 0x01);  // S wall incl. frame row 58
  FillRectAttr(room, 2, 4, 4, 61, 0x01);    // W wall
  FillRectAttr(room, 59, 4, 61, 61, 0x01);  // E wall
  FillRectAttr(room, 31, 5, 32, 6, 0xF0);   // locked key door
  FillRectAttr(room, 31, 4, 32, 4, 0x00);
  FillRectAttr(room, 31, 59, 32, 63, 0x8E);  // grand exit doorway
  room.doors.push_back(MakeDoor(/*position=*/7, DoorDirection::South, 0x0A));
  room.doors.push_back(MakeDoor(/*position=*/1, DoorDirection::North, 0x1C));

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];
  const DungeonPathPortal* north = nullptr;
  for (const auto& portal : audit.portals) {
    if (portal.id.find("door_N") != std::string::npos) {
      north = &portal;
    }
  }
  ASSERT_NE(north, nullptr);
  EXPECT_GE(north->approach_y, 7) << "approach must be inside the room";

  const auto* pair = FindPair(audit, "door_S", "door_N");
  ASSERT_NE(pair, nullptr);
  EXPECT_EQ(pair->min_capability, PathCapability::kFoot);
}

TEST(DungeonPathAuditTest, InnerShutterIsReachedAndLeftAtEitherFace) {
  // A closed inner N shutter (F0) splits the room at row 36 (cf. $4B/$BC).
  // Route legs reach it from below and continue from it above, so the door
  // is a portal at both faces, while the shutter itself stays solid.
  DungeonPathRoomInput room;
  room.room_id = 0x4B;
  room.has_collision_maps = true;
  room.upper_collision.fill(0x00);
  room.lower_collision.fill(0x01);
  FillRectAttr(room, 0, 0, 63, 3, 0x01);
  FillRectAttr(room, 0, 60, 63, 63, 0x01);
  FillRectAttr(room, 0, 0, 3, 63, 0x01);
  FillRectAttr(room, 60, 0, 63, 63, 0x01);
  FillRectAttr(room, 4, 34, 59, 39, 0x01);   // dividing wall
  FillRectAttr(room, 15, 34, 16, 39, 0x80);  // doorway
  FillRectAttr(room, 15, 37, 16, 38, 0xF0);  // closed shutter
  room.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::North, 0x36));
  room.objects.emplace_back(0xF99, 16, 20, 0, 0);  // chest_0 above
  room.objects.emplace_back(0xF99, 40, 50, 0, 0);  // chest_1 below

  const auto report = AuditDungeonPaths({room});
  ASSERT_EQ(report.rooms.size(), 1u);
  const auto& audit = report.rooms[0];
  const auto* above = FindPair(audit, "door_N", "chest_0");
  ASSERT_NE(above, nullptr);
  EXPECT_EQ(above->min_capability, PathCapability::kFoot);
  const auto* below = FindPair(audit, "door_N", "chest_1");
  ASSERT_NE(below, nullptr);
  EXPECT_EQ(below->min_capability, PathCapability::kFoot);
  const auto* across = FindPair(audit, "chest_0", "chest_1");
  ASSERT_NE(across, nullptr);
  EXPECT_EQ(across->min_capability, PathCapability::kUnreachable);
}

// ---------------------------------------------------------------------------
// 5c. N/S paired 0x81 shutters ($097 N pos0 <-> $087 S pos6, x=16 rail)
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditTest,
     InterRoomNorthSouthPairedOosd081ShuttersAreCartOnlyAndAxisAligned) {
  // $087 is directly north of $097. N pos0 anchor (14,4) pairs with S pos6
  // anchor (14,58); aperture x=15..16, aligned rail x in [14..16].
  auto r97 = MakeWalledFloorRoom(0x97);
  r97.doors.push_back(MakeDoor(/*position=*/0, DoorDirection::North,
                               kOosdMinecartPortalShutterDoorType));
  AddVertRail(r97, 16, 5, 30, /*cap_north=*/false, /*cap_south=*/true);

  auto r87 = MakeWalledFloorRoom(0x87);
  r87.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::South,
                               kOosdMinecartPortalShutterDoorType));
  AddVertRail(r87, 16, 40, 60, /*cap_north=*/true, /*cap_south=*/false);

  const auto report = AuditDungeonPaths({r97, r87});
  ASSERT_EQ(report.rooms.size(), 2u);
  EXPECT_EQ(CountFindings(report.all_findings, "door_cart_mismatch"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_on_foot"), 0);
  EXPECT_EQ(CountFindings(report.all_findings, "cart_bypass_with_feather"), 0);

  bool found_cart_crossing = false;
  for (const auto& pair : report.inter_room_pairs) {
    if (pair.from_room_id == 0x97 && pair.to_room_id == 0x87 &&
        pair.min_capability == PathCapability::kFootFeatherCart) {
      found_cart_crossing = true;
      break;
    }
  }
  EXPECT_TRUE(found_cart_crossing);

  // Shifting the $087 rail to x=20 (outside the [14..16] slot) is a mismatch.
  auto r87_bad = MakeWalledFloorRoom(0x87);
  r87_bad.doors.push_back(MakeDoor(/*position=*/6, DoorDirection::South,
                                   kOosdMinecartPortalShutterDoorType));
  AddVertRail(r87_bad, 20, 40, 60, /*cap_north=*/true, /*cap_south=*/false);
  const auto bad_report = AuditDungeonPaths({r97, r87_bad});
  EXPECT_GE(CountFindings(bad_report.all_findings, "door_cart_mismatch"), 1);
}

TEST(DungeonPathAuditTest,
     CrystalPegDown0x66WalkableWhilePegUp0x67BlocksFootAndWideFeather) {
  auto make_peg_room = [](uint8_t tile_attr, int width) {
    auto room = MakeWalledFloorRoom(0xB9);
    room.doors.push_back(MakeDoor(/*position=*/2, DoorDirection::West, 0x00));
    room.doors.push_back(MakeDoor(/*position=*/8, DoorDirection::East, 0x00));
    FillRectAttr(room, 28, 4, 28 + width - 1, 59, tile_attr);
    return room;
  };

  auto find_door_pair = [](const DungeonPathAuditReport& rep) {
    for (const auto& pair : rep.rooms[0].portal_pairs) {
      if (pair.from_portal_id.find("door_W") != std::string::npos &&
          pair.to_portal_id.find("door_E") != std::string::npos) {
        return pair.min_capability;
      }
    }
    return PathCapability::kUnreachable;
  };

  DungeonPathAuditOptions opts;
  opts.feather_span_tiles = 3;

  // 0x66 (Crystal peg down / Orange 0x00B9) is lowered at entry ($7EC172 == 0)
  // and therefore walkable on foot regardless of barrier width.
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x66, 4)}, opts)),
            PathCapability::kFoot);

  // 0x67 (Crystal peg up / Blue 0x00B8) is raised at entry: 4 tiles exceeds
  // feather_span_tiles=3 (unreachable), while 2 tiles is Feather-jumpable.
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x67, 4)}, opts)),
            PathCapability::kUnreachable);
  EXPECT_EQ(find_door_pair(AuditDungeonPaths({make_peg_room(0x67, 2)}, opts)),
            PathCapability::kFootFeather);
}

// ---------------------------------------------------------------------------
// 6. CLI DungeonPathAuditCommandHandler end-to-end JSON & text tests
// ---------------------------------------------------------------------------

TEST(DungeonPathAuditCliTest,
     ReplayAssertionRequiresExplicitInputsAndOwnScope) {
  cli::handlers::DungeonPathAuditCommandHandler handler;
  using Args = cli::resources::ArgumentParser;
  EXPECT_TRUE(
      handler
          .ValidateArgs(Args({"--assert=earned_mask_dive",
                              "--oracle-root=/trusted", "--receipt=file.json"}))
          .ok());
  EXPECT_FALSE(handler
                   .ValidateArgs(Args(
                       {"--assert=earned_mask_dive", "--receipt=file.json"}))
                   .ok());
  EXPECT_FALSE(
      handler
          .ValidateArgs(Args({"--assert=pre_mask_w0", "--oracle-root=/trusted",
                              "--receipt=file.json", "--all"}))
          .ok());
}

TEST(DungeonPathAuditCliTest, KitQueriesDeclareUnmodeledInventory) {
  cli::handlers::DungeonPathAuditCommandHandler handler;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(test::BuildRoomCensusTestRom()).ok());
  std::string output;
  auto status =
      handler.Run({"--room=0x25", "--kit=feather,goron_mask", "--allow-cart",
                   "--without=feather", "--from=0x25@8,8,0", "--to=0x25@8,10,0",
                   "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("yaze.dungeon.kit_route.v1"));
  EXPECT_THAT(output, HasSubstr("\"cart_boarding_admitted\": true"));
  EXPECT_THAT(output, HasSubstr("\"feather_jumps_admitted\": false"));
  EXPECT_THAT(output, HasSubstr("goron_mask"));
  EXPECT_THAT(output, HasSubstr("\"status\": \"unknown\""));
  EXPECT_THAT(output, HasSubstr("missing_collision_rooms"));
}

TEST(DungeonPathAuditCliTest, ValidateArgsAndRunOnSyntheticRom) {
  cli::handlers::DungeonPathAuditCommandHandler handler;
  EXPECT_FALSE(handler.ValidateArgs(cli::resources::ArgumentParser({})).ok());
  EXPECT_TRUE(
      handler.ValidateArgs(cli::resources::ArgumentParser({"--room=0x25"}))
          .ok());
  EXPECT_TRUE(handler
                  .ValidateArgs(cli::resources::ArgumentParser(
                      {"--rooms=0x97,0x98", "--feather-span=3"}))
                  .ok());
  EXPECT_FALSE(handler
                   .ValidateArgs(cli::resources::ArgumentParser(
                       {"--room=0x25", "--feather-span=99"}))
                   .ok());

  Rom rom;
  // A zero-filled cartridge has no object pointer table, so it cannot be used
  // as an empty walkable room. Use the shared fixture's terminated stream.
  ASSERT_TRUE(rom.LoadFromData(test::BuildRoomCensusTestRom()).ok());
  std::string json_out;
  ASSERT_TRUE(handler
                  .Run({"--room=0x25", "--feather-span=3", "--format=json"},
                       &rom, &json_out)
                  .ok());
  EXPECT_THAT(json_out, HasSubstr("\"feather_span_tiles\": 3"));
  EXPECT_THAT(json_out, HasSubstr("\"rooms_emitted\": 1"));
  EXPECT_THAT(json_out, HasSubstr("\"status\": \"success\""));

  std::string text_out;
  ASSERT_TRUE(
      handler.Run({"--room=0x25", "--format=text"}, &rom, &text_out).ok());
  EXPECT_THAT(text_out, HasSubstr("Dungeon Path Audit"));
}

}  // namespace
namespace {
using ActionJson = nlohmann::json;

ActionJson DeclaredArc(std::string id, std::string from, std::string to, int hp,
                       int magic) {
  return {
      {"id", id},
      {"action", "fixture: " + id},
      {"from", from},
      {"to", to},
      {"required_items", ActionJson::array()},
      {"trace_ref", "test fixture: explicit costs for " + id},
      {"hp_cost", {{"green", hp}, {"blue", hp}, {"red", hp}}},
      {"magic_cost", {{"normal", magic}, {"half", magic}, {"quarter", magic}}}};
}

ActionJson BudgetFixture() {
  auto hazard = DeclaredArc("hazard", "source", "goal", 8, 0);
  hazard["hp_cost"]["blue"] = 4;
  auto spell = DeclaredArc("spell", "source", "goal", 0, 8);
  spell["required_items"] = {"fire_rod"};
  spell["magic_cost"]["half"] = 4;
  auto span = DeclaredArc("jump", "source", "goal", 0, 0);
  span["reach"] = {{"unit", "tile8"}, {"distance", 4}, {"maximum", 3}};
  return {{"schema", "yaze.dungeon.action_graph.v1"},
          {"rom_sha256", std::string(64, 'a')},
          {"portals", {"source", "mid", "goal"}},
          {"unmodeled_mechanics", {"enemy timing"}},
          {"arcs",
           {hazard, spell, span, DeclaredArc("detour", "source", "mid", 1, 1),
            DeclaredArc("finish", "mid", "goal", 0, 0),
            DeclaredArc("wait", "mid", "mid", 0, 0)}}};
}

TEST(DungeonActionRouteTest, ParetoTradeoffsAndWitnesses) {
  auto graph = BudgetFixture();
  DungeonActionBudget q;
  q.from = "source";
  q.to = "goal";
  q.hp = 12;
  q.magic = 8;
  q.inventory = {"fire_rod"};
  auto result = FindDeclaredDungeonActionRoutes(
      graph.dump(), graph["rom_sha256"].get<std::string>(), q);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& witnesses = result->at("witnesses");
  ASSERT_EQ(witnesses.size(), 3);
  std::set<std::pair<int, int>> survivors;
  for (const auto& path : witnesses) {
    survivors.emplace(path.at("remaining_hp").get<int>(),
                      path.at("remaining_magic").get<int>());
    EXPECT_EQ(path.at("steps").back().at("to"), "goal");
    EXPECT_FALSE(
        path.at("steps").front().at("trace_ref").get<std::string>().empty());
  }
  const std::set<std::pair<int, int>> expected = {{4, 8}, {12, 0}, {11, 7}};
  EXPECT_EQ(survivors, expected);
  EXPECT_EQ(result->at("arcs_blocked_at_explored_states").at("reach"),
            ActionJson::array({"jump"}));
}

TEST(DungeonActionRouteTest, InexpensiveDetourAndLethalShortcut) {
  const auto graph = BudgetFixture();
  DungeonActionBudget q;
  q.from = "source";
  q.to = "goal";
  q.hp = 8;
  q.magic = 2;
  q.inventory = {"fire_rod"};
  q.withheld = {"fire_rod"};
  auto result =
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& witnesses = result->at("witnesses");
  ASSERT_EQ(witnesses.size(), 1);
  EXPECT_EQ(witnesses[0]["remaining_hp"], 7);
  EXPECT_EQ(witnesses[0]["remaining_magic"], 1);
  EXPECT_EQ(witnesses[0]["steps"][0]["arc"], "detour");
  EXPECT_EQ(result->at("arcs_blocked_at_explored_states").at("items"),
            ActionJson::array({"spell"}));
  q.hp = 1;
  q.magic = 0;
  result =
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->at("status"), "unknown_no_feasible_declared_route");
  EXPECT_TRUE(result->at("witnesses").empty());
  EXPECT_EQ(result->at("unmodeled_mechanics"),
            ActionJson::array({"enemy timing"}));
}

TEST(DungeonActionRouteTest, TiersAndMeasuredReach) {
  auto graph = BudgetFixture();
  DungeonActionBudget q;
  q.from = "source";
  q.to = "goal";
  q.hp = 5;
  q.magic = 4;
  q.inventory = {"blue_mail", "half_magic", "fire_rod"};
  q.mail = "blue";
  q.magic_upgrade = "half";
  auto result =
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->at("witnesses").size(), 3);
  graph["arcs"][2]["reach"]["maximum"] = 4;
  result =
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q);
  ASSERT_TRUE(result.ok());
  ASSERT_EQ(result->at("witnesses").size(), 1);
  EXPECT_EQ(result->at("witnesses")[0]["steps"][0]["reach"]["unit"], "tile8");
  q.withheld.insert("blue_mail");
  EXPECT_FALSE(
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q)
          .ok());
}

TEST(DungeonActionRouteTest,
     RejectsWrongCartAndMalformedCostsEvenOnUnselectedTier) {
  auto graph = BudgetFixture();
  DungeonActionBudget q;
  q.from = "source";
  q.to = "goal";
  q.hp = 8;
  q.magic = 0;
  EXPECT_EQ(
      FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'b'), q)
          .status()
          .code(),
      absl::StatusCode::kFailedPrecondition);
  for (const ActionJson& invalid :
       {ActionJson(-1), ActionJson(0.5), ActionJson("0")}) {
    graph["arcs"][0]["hp_cost"]["red"] = invalid;
    EXPECT_FALSE(
        FindDeclaredDungeonActionRoutes(graph.dump(), std::string(64, 'a'), q)
            .ok());
  }
}

TEST(DungeonActionRouteTest, HandlerSeparatesGraphAndGeometryInputs) {
  cli::handlers::DungeonPathAuditCommandHandler handler;
  using cli::resources::ArgumentParser;
  std::vector<std::string> args = {"--action-graph=fixture.json",
                                   "--from",
                                   "source",
                                   "--to=goal",
                                   "--kit=foot",
                                   "--hp=1",
                                   "--magic",
                                   "0"};
  EXPECT_TRUE(handler.ValidateArgs(ArgumentParser(args)).ok());
  args.push_back("--room=0x89");
  EXPECT_FALSE(handler.ValidateArgs(ArgumentParser(args)).ok());
  std::vector<std::string> profile = {"--action-graph",     "g",
                                      "--from=s",           "--to=t",
                                      "--entry-profiles=p", "--entry-stop=D6",
                                      "--scenario=low"};
  EXPECT_TRUE(handler.ValidateArgs(ArgumentParser(profile)).ok());
  profile.push_back("--kit=hammer");
  EXPECT_FALSE(handler.ValidateArgs(ArgumentParser(profile)).ok());
}
}  // namespace

}  // namespace yaze::zelda3
